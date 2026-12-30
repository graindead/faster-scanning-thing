# Faster Scanning Thing (FST)

[![Codacy Badge](https://app.codacy.com/project/badge/Grade/6e6cb06e01074ae1ba30eb7c46b255bc)](https://app.codacy.com/gh/graindead/faster-scanning-thing/dashboard)

> [!IMPORTANT]
> **AI disclosure:** Faster Scanning Thing is written with an AI model (Anthropic's Claude, through Claude Code).
> Every change is tested against the unmodded game before release.

FST is an optimization and quality-of-life mod for Clone Hero v1.1.0.6169 (64-bit Windows).
Mostly it speeds up parts of the game that do more work than they need to, around song
libraries, without changing their results. It also adds a few things around rescanning, and
lets songs with very long paths load. It's a single file, `winhttp.dll`, that goes in your
Clone Hero folder.

What it changes:

- Song scans take less time: with about 32,000 charts, the first full scan takes about a
  minute, later full scans about 4 s and a rescan 1.6 s (see [Speed](#speed); yours depend on your
  library, CPU and drive). The song cache
  holds the same songs as without FST, minus the repeated names each rescan adds (see
  [How it works](#how-it-works)).
- F9 starts a rescan from the main menu, song select or an online lobby, and other programs
  (Truss, for one) can ask for one too.
- When you join a server, your song list is sent to it all at once instead of over about 600
  frames.
- In online songs with 2 to 4 players, F8 keeps your highway in the middle at its single-player
  size, with the others smaller beside it (see [Highway layouts](#highway-layouts)).
- The mouse works in the online server list: scroll, point and click to join (see
  [Mouse in the server browser](#mouse-in-the-server-browser)).
- While the game is in the background, it's capped at 60 fps.
- The results of every song you play are kept, so Truss can show where you miss notes even in
  songs you played while it was closed (see [Play history](#play-history)).
- Songs whose files have paths of 260 characters or more load, if Windows' long paths setting
  is on (see [Long paths](#long-paths)). Without FST the game lists them in `badsongs.txt`.

Everything else in the game is left alone.

## Speed

With a library of about 32,000 charts on an SSD, on Clone Hero v1.1.0.6169:

| | Time |
|---|---|
| First full scan | about 60 s |
| Full scans after that | about 4 s |
| F9 rescan | 1.6 s |
| Loading the song cache when the game starts | 0.16 s |

- **Full scan:** no song cache, from the start of the scan until the cache is written; the game
  starting up isn't counted. The first one is with the song files read from the drive, and most of it is
  Windows Defender checking each file as it's opened. After that, FST only opens songs that are new or
  changed; the time here is from right after a restart of the PC.
- **F9 rescan:** with the song cache already there and nothing changed, from pressing F9 to the end
  of the scan. The first one with a new FST version takes about 4 s, for its self-checks.
- **Loading the song cache:** part of every start of the game.

How long they take for you depends on your library, your CPU and your drive. FST slows down when the
PC is busy with something else, such as a stream, so a full scan takes longer then.

## Install

1. Download `winhttp.dll` from the [latest release](../../releases/latest).
2. Put it in your Clone Hero folder, next to `Clone Hero.exe`.
3. Start Clone Hero.

FST keeps its files in a folder named `FST`, next to the dll: `FST.log`, listing what it switched
on and how long each full scan took, `FST.status` (see
[Rescanning from Truss](#rescanning-from-truss)), `FST.midcheck` (see
[How it works](#how-it-works)), `FST.scanned` (what it read from your songs, so unchanged ones
aren't read again) and `FST.plays` (see [Play history](#play-history)). Files that
v2.3.0 and older left next to the dll are moved there. Once you've pressed F8 in an online song
there's also `FST.ini`, next to the dll (see [Highway layouts](#highway-layouts)). To uninstall,
delete `winhttp.dll` (and the `FST` folder and `FST.ini`).

The dll isn't code-signed, and a couple of antivirus engines flag it on VirusTotal (2 of 69 for
v1.4.0), most likely because it's an unsigned dll that patches a game in memory, which is also
what a lot of malware does. If you'd rather not trust a download, the source is all here and
building it takes one command (see [For developers](#for-developers)).

## Song scans

Clone Hero scans one song folder at a time. Running the scan under a profiler showed most of the
time going into overhead rather than the actual work: looking up types through reflection,
locking lists that are almost always empty, waiting on the disk, and a slow MD5. FST makes those
steps cheaper. It doesn't change what the scan does or the order it does it in.

Scan times are in [Speed](#speed); the details are under
[How it works](#how-it-works).

## F9 to rescan

F9 does the same thing as Settings > Scan Songs > Yes, with the usual scanning screen. If you
press it in song select, the list refreshes when the scan finishes.

With a song cache already there, a rescan only reads songs that changed, but the game still checks
every song and walks the whole Songs folder; FST speeds those parts up too (see [Speed](#speed)).
The first rescan of each FST version is a little slower because FST compares its folder walk with
the game's own once (the result is kept in `FST.midcheck`). Both find the same songs.

In an online lobby, F9 rescans and then sends your updated song list to the server the same way
the game does when you join, so the shared song list updates without rejoining. If the rescan
didn't change anything, nothing is sent.

With no song cache at all, the game scans by itself on the title screen without showing it. Press
F9 on the main menu to bring up the scanning screen.

F9 only starts a scan when Clone Hero is the focused window and no scan is already running:

| | Where F9 works |
|---|---|
| Offline | main menu, song select |
| Online | the lobby screen only (not online song select, not in a song, not the pause menu) |

If your song list is still being sent to the server (right after joining, say), F9 does nothing;
try again once it's done.

## Rescanning from Truss

Programs on the same PC can ask Clone Hero for a rescan while it's running, so a chart
downloader can make new charts show up without you pressing F9. Truss has a "Rescan in Clone
Hero" button on its Library page (it only appears while Clone Hero is running with FST), and an
optional setting to rescan when a batch of downloads finishes.

A request is handled exactly like F9, with the same rules (main menu or song select offline, the
lobby screen online, not while a scan is running or your song list is still being sent), except
that Clone Hero doesn't need to be the focused window. If you're in a song or another menu, the
request is turned down rather than saved for later, and the program that asked is told why.

For anyone writing such a program:

- **Asking.** FST creates an auto-reset event named `Local\FST.Rescan` when the game starts.
  `OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\FST.Rescan")` only succeeds while Clone Hero is
  running with FST; `SetEvent` on it asks for one rescan. It's only visible to programs in your
  own Windows session, and there's no network port. Close the handle afterwards, or the event
  outlives the game.
- **Hearing back.** FST rewrites `FST\FST.status` in Clone Hero's folder (up to v2.3.0,
  `FST.status` next to the dll) whenever a rescan starts, finishes or is turned down, whether it was
  asked for or F9 was pressed:

  ```json
  {"state": "done", "reason": "", "seconds": 3.1, "at": "2026-12-05T05:03:58.260Z", "source": "request", "version": "1.7.0"}
  ```

  `state` is `idle` (just started), `scanning`, `done` (with `seconds`) or `refused` (with
  `reason`, a short sentence such as "Go to the main menu or song select" or "A scan is already
  running"). `at` is UTC, `source` is `request` or `f9`. Read it a few times a second after
  asking and ignore anything older than your request. The file holds one answer, so a second
  request while a scan runs replaces `scanning` with its refusal; the scan still ends with `done`.

FST never acts on anything else in the file, and nothing but the event starts a scan.

## Highway layouts

With 2 to 4 players the game squeezes the highways together, and with 3 or 4 it tilts them too.
Press F8 during an online song to switch between the game's layout and these:

| Players | Layouts |
|---|---|
| 2 | your highway in the middle, the other on its left or right |
| 3 | your highway in the middle, one on each side |
| 4 | your highway in the middle, two on one side (left or right; stacked or in a row) and one on the other |

Your highway looks exactly as it does in single player, and the others are smaller. FST
remembers one choice for 2 players, one for 3 and one for 4 (in `FST.ini`), and switches to it when a
song starts. Songs with several players on one PC, and songs you only watch, keep the game's layout.

The layouts have been tested with simulated lobbies, not yet in a real one.

## Mouse in the server browser

In the online server list, the mouse wheel scrolls, pointing at a server highlights it, and clicking
it does the same as pressing green. The highlight goes away while the mouse is off the servers; moving
with the frets brings it back, and so does green, which then joins on the next press. A click within 0.3 seconds of the list changing under the mouse is
ignored, so you don't join a different server than the one you aimed at. The guitar, controller and
keyboard work as before.

The heading row also gets a Refresh button, which does the same as pressing yellow, and two headings
that wrongly said "Mode" now say "Server" and "Joinable".

Clicking the headings sorts by several columns at once: the one clicked first decides, and the next
ones order the servers that are equal in it. Joinable always comes before the others, whenever it's
clicked: with joinable and players, the joinable servers are on top, the fullest first. A second
click on a heading turns its order around and a third takes it out. The sorting stays when you refresh or
come back to the list, until you close the game.
The blue fret still sorts by one column at a time.

To turn it off, add this to `FST.ini` (next to the dll; make the file if there isn't one):

```ini
[serverlist]
mouse=0
```

## Mouse in the menus (experimental)

Off by default; `menu_mouse=1` in [Settings](#settings) turns it on. Pointing at a row highlights it,
clicking does what green does, right-clicking what red does, and the wheel moves through the menu or
scrolls it. In the game's settings one click flips a checkbox, a dropdown opens a list to choose from
and sliders can be dragged. Clicking a player's bar at the bottom opens their profile.
The highlight goes away while the mouse is off the rows, as in the server browser, except in the song
list and the settings' categories. The guitar, controller and keyboard work as before.

In the song list, pointing at a song only highlights it. A click chooses it and plays its preview, which
goes on while you point at others, and clicking it again opens it. Holding the button does what holding
green does: it starts a setlist with that song or, with a setlist open, plays the setlist. The wheel moves
one song at a time. Off the list, the highlight goes back to the chosen song.

The coloured frets in the bar over the list are buttons too: click one to press it, or hold the mouse on it
for what it does when held. A right-click closes search and the scoring info.

## Escape to pause

Escape pauses a song, exactly as Start does: FST calls the game's own pause for the first player on
this PC. Online that means the song keeps going behind the pause menu, as it does with Start. It only
pauses; it doesn't resume.

## Play history

After each song, Clone Hero writes its results to `scorestats.json`: your score, how many notes
you hit in each section and so on. It only ever holds the last song. FST copies each one to
`FST.plays`, in its `FST` folder, one play to a line, and Truss adds them to Missed notes the next
time it's open.

The game's results only count your misses by section. FST adds which notes they were: when the game
takes each player down after a song, FST reads the hit or missed mark the game keeps on every note,
and puts the missed ones' positions in the chart (in ticks) at the end of that line, as
`fst_missed`. Truss uses them for Weak spots.

In single player it also adds where you used Star Power (`sp`: the start and end of each activation,
in ticks). The game only keeps how many there were, so FST notes each one as it happens. That's the
one part of this that runs during a song: twice per activation, right after the game's own code. It
only reads your place in the chart and never changes your input, timing or score. The notes the game
marked as squeezed are added too, read after the song like the missed ones: `squeezed_in` got Star
Power only because they were hit early or late, `squeezed_out` lost it within 70 ms of its end.

FST only reads the game's file, on a low-priority thread that looks once a second whether it has
changed, and nothing leaves your computer. If the game closes right after a song, that play is
added the next time it starts. When `FST.plays` is over 8 MB (roughly 1,500 plays) as the game
starts, the oldest half is dropped. To turn it off, see [Settings](#settings).

## Sending your song list online

When you join a server, the game sends it your whole song list in batches of 50, one batch per
frame. While that's happening the lobby runs at about 30 frames a second, so a large library
takes a while to send. FST queues all the batches in one frame instead, and the game's network
code sends them as fast as the server confirms them. The messages and their order are the same.

How long it takes depends mostly on your connection and the server. This also applies to the upload after an F9 rescan in a lobby.

## Frame cap in the background

Clone Hero can run uncapped when you alt-tab out of it, especially in borderless fullscreen, and
keep your GPU busy while you're doing something else. This happens without mods too. The game
switches vsync on when it pauses and relies on that to limit it, but a covered borderless window
doesn't wait for vsync.

FST caps the game at 60 fps while it isn't the active window (menus, song select and the pause
menu, which is where you end up after alt-tabbing out of a song). When you switch back, it
restores the game's own frame settings. Nothing is saved to your settings. Keeping this on is
recommended; it can be turned off in [Settings](#settings).

## Long paths

Windows limits paths to 260 characters unless a program says it can handle longer ones, and Clone
Hero doesn't. Songs deep in a pack, with long folder names, can go past that: the game can't open
their `song.ini` or chart, and lists them in `badsongs.txt` as having no valid metadata file. On a
31,000-chart library that was 15 songs, with paths of 250 to 277 characters.

When it loads, FST marks the game as able to handle long paths, the same as a program that says so
itself. Windows then lets every part of the game (scanning, audio, album art, video) open those
files, but only if its own long paths setting is on: the registry value `LongPathsEnabled` under
`HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Control\FileSystem` set to `1` (Group Policy calls
it "Enable Win32 long paths"). FST doesn't change that setting. `FST.log` says `long paths: on`
when it works, or that the setting is off.

This is the one thing in FST that changes the scan's results: those songs are added to the song
cache like any other. Every other song stays the same. To turn it off, see [Settings](#settings).

## Settings

Everything but the mouse in the menus and `fast_scans` is on by default. These can be changed in `FST.ini` (next to
the dll; make the file if there isn't one), or in Truss under Settings > FST. A change applies within
a second, also in the middle of a song; the game doesn't have to be restarted. The highway layouts and
the server browser's `mouse` setting work the same way. After turning `long_paths` on, rescan to add the
songs that were left out.

```ini
[options]
background_cap=0
play_history=0
long_paths=0
escape_pause=0
menu_mouse=1
fast_scans=1
```

| Setting | What it does |
|---|---|
| `background_cap` | the [frame cap in the background](#frame-cap-in-the-background). Keeping it on is recommended: without it the game can run uncapped behind other windows and keep your GPU busy |
| `play_history` | the [play history](#play-history), which Truss's Missed notes, Weak spots and squeeze marks use |
| `long_paths` | [long path](#long-paths) support |
| `escape_pause` | [Escape to pause](#escape-to-pause) |
| `menu_mouse` | the [mouse in the menus](#mouse-in-the-menus-experimental); experimental, off unless set to `1` |
| `fast_scans` | reads up to 16 files at a time during a scan, however busy the PC is; off unless set to `1`. It can slow down everything else while it scans, so leave it off if you stream |

The rest are environment variables, set before starting the game. `0` in the last three turns the same
thing off as the settings above, but until the game is closed, whatever `FST.ini` says:

| Variable | Default | What it does |
|---|---|---|
| `FST_ONLINE_F9` | on | `0` turns off F9 in online lobbies |
| `FST_SEND_CHUNKS` | all | song-list batches sent per frame online, instead of all at once; `1` is the game's own pace, `0` turns it off |
| `FST_SNAPSHOT` | on | `0` turns off the one-listing-per-scan shortcut (see How it works) |
| `FST_MIDSCAN` | on | `0` turns off FST's own reading of `.mid` charts; `check` reads every chart both ways and compares (slower, for testing) |
| `FST_CHARTSCAN` | on | the same for `.chart` charts |
| `FST_NAMES` | on | `0` keeps the repeated names a rescan adds to the song cache, as the game does |
| `FST_REMEMBER` | on | `0` reads every song again on a full scan, and doesn't use or save `FST.scanned` |
| `FST_SAMECACHE` | on | `0` saves the song cache after every scan, also when nothing changed |
| `FST_BACKGROUND_FPS` | `60` | frame cap while in the background; `0` turns it off |
| `FST_PLAYS` | on | `0` turns off the play history (see [Play history](#play-history)) |
| `FST_LONGPATHS` | on | `0` turns off long path support (see [Long paths](#long-paths)) |

## Game version

FST v2.0.0 and later only work with Clone Hero v1.1.0.6169; for v1.1.0.6161, use FST v1.9.0. FST
patches the game in specific places, so it checks the game build first. On any other version it
writes a line in its log and changes nothing in it, and the game runs normally. A new Clone Hero version
needs a matching FST update. Two things don't depend on the game's build and stay on: long paths
and the play history.

## How it works

For each song folder, the scan reads `song.ini`, reads the chart, works out note counts and
difficulties, and fingerprints the chart with MD5. At the end it saves everything to
`songcache.bin`. FST changes these steps:

**Creating objects.** While reading a chart, the game creates a very large number of small
short-lived objects (about 250 million for a 31,000-chart library). They come from an object pool, and when
the pool is empty the game makes a new one with `Activator.CreateInstance`, which looks the type
up through reflection each time. That was about 38% of the scan. FST creates the object
directly, running the same constructor. The first object of each type still goes through the
game's code, so FST can check the result is the same.

**Empty pools.** Before creating an object, the pool locks this thread's spare list to look for
one to reuse, then another thread's list. During a scan those lists are nearly always empty, and
only the owning thread adds to its list, so FST checks the count first and skips the lock when
it's empty. When there is something to reuse, the game's own code handles it.

**Reading files ahead.** Several background threads read `song.ini` and chart files a little ahead
of the scan, in the same order, and the game gets the same bytes from memory instead of waiting on
the disk. They also compute each chart's MD5 and run FST's chart readers (below) on it, so the
scan only has to pick up the answer, after checking the bytes are identical. Each file is handed
over once. If the scan gets ahead of them, they skip to where it is. Anything that wasn't read
ahead is read by the game as usual, and `song.ini` is still decoded by the game's own code.

A virus scanner checks each file as it's opened, which can keep about one CPU core busy for every
thread that reads. So FST looks at how busy the whole PC is ten times a second: under 40% it lets
one more thread read (up to 8), over 50% one fewer, down to a single one. `fast_scans=1` turns that
limit off and uses up to 16 threads, leaving a quarter of the CPU's cores free.

**Remembering files.** FST keeps what the scan needs from each `song.ini` and chart in `FST.scanned`,
with the file's size and times. If those are the same in the next scan, FST answers from there and the
file isn't opened. One in 512 is read anyway and compared, and if one ever differs, FST throws away
what it remembered and reads everything again. A damaged `FST.scanned` is ignored. `FST_REMEMBER=0`
turns this off.

**Folder listings.** For each song folder the scan asks Windows for the list of files in it.
FST has already listed that folder, in the listing described next or on the background threads from
the previous step, so it hands the game the same list instead of asking Windows again. For
the first 200 folders of each scan FST also lets the game list them itself and compares the two;
if they ever differed, it would stop doing this for the rest of the session.

**One listing of the Songs folder.** Before scanning, the game loads its song cache and checks,
one file at a time, that every cached song's `song.ini`, chart and folder are still there and
unchanged (about 90,000 checks), and lists every cached song's folder. Then it walks the whole
Songs folder to find song folders. When a scan starts, FST lists the Songs folder once, on several
threads, and answers all of those from that listing. It
checks the first 300 answers of each kind against Windows, compares the first folder walk of each
session with the game's own walk in full, and switches any part off for the rest of the session
if anything differs. `FST_SNAPSHOT=0` turns this off.

**Reading .mid and .chart charts.** For each chart, the game reads every event of the MIDI file into an
object, builds every note, and then keeps only a few facts: which difficulties each instrument
has notes in, whether the drums count as pro drums, and whether the song has lyrics. That was the
biggest single cost of a scan. FST reads those facts straight from the file's bytes, then lets the
game do the rest of that step as usual (fingerprint, duplicate check). `.chart` files get the
same treatment: the game splits the text into tokens and builds every note, and FST reads the
same facts straight from the text. The rules were worked out with hundreds of test charts and then
checked against the game's own results for every `.mid` and `.chart` chart in a 31,000-chart
library, with no differences. Anything unusual goes to the game's code: a malformed or oddly
laid-out file, lyrics on the edge of a vocal phrase, or a `.chart` that isn't plain UTF-8 text.
Songs the game lists under "lyrics that do not have matching vocal note events" in
`badsongs.txt` get the same entry from FST.
For each of the two kinds, the first 200 charts are read both ways and compared, and any
difference switches FST's reading of that kind off until the game restarts. FST remembers in
`FST.midcheck` how many have matched, so the check carries over between sessions and small F9
rescans don't redo it; after that, one chart in 512 is still compared. A difference also resets
the count, and a new FST version starts it over.

**MD5.** Chart fingerprints are computed with Windows' built-in MD5, usually ahead of time on the
background threads. FST only uses a precomputed result after checking the bytes are identical. The
first one is also checked against the game's own MD5; if they ever differed, FST would switch back
to the game's.

**Text matching in .chart files.** The `.chart` reader checks the start of every line with
`StartsWith`, which in this build runs through generic code meant for any data type. For text
that's a length check and a byte comparison, so FST does that directly.

**Saving the cache.** After the scan, the game checks the last-modified time of each song's
`song.ini` and chart, about 60,000 checks one after another. FST runs those checks on a few
threads just before that step and hands the results over as the game asks for them.

**An unchanged cache.** The game saves the whole song cache after every rescan. FST skips that if the
file would come out the same: no song was added or changed, the scan wrote to no `song.ini`, nothing else has
touched the file, and its number of songs, names and overall fingerprint match what the game has. The first time,
and now and then after that, the game saves it anyway and FST compares the two files; if they differ,
the cache is saved after every scan again. `FST_SAMECACHE=0` turns this off.

**Repeated names.** The song cache starts with tables of every song name, artist, album and so on.
Loading the cache fills those tables but not the lookup the game uses to avoid adding a name twice,
so every rescan adds second copies for the songs it reads again, and they stay in the cache for
good. A cache that had been through about 300 rescans held 1.19 million names, 59,000 of them
different, and all of them were loaded at every start and every rescan. Just before the cache is
written, FST keeps the first copy of each and points the songs at it, after checking that every
song's names are where the tables say. `FST_NAMES=0` turns this off.

**F9.** FST checks for F9 from the game's menu code once per frame. When it's pressed, it runs
the same three steps as the Settings menu's Yes button: start the scan, show the scanning screen,
and wait for it to finish. In an online lobby, if the scan changed your song list's fingerprint,
FST resets the game's song-sync state to how it is on a fresh join and calls the game's own code
that sends the fingerprint. The server then asks for the full list as it would on a join.

**Sending the song list.** While the list is being sent, the lobby's update code calls a small
function each frame that sends the next 50 songs. FST replaces that function with one that calls
the game's own sender until the whole list is queued. Each message is fully written before the next one
is built, so they can't get mixed up.

### Things that didn't work

Splitting the scan across all CPU cores made it slower, because
every one of those objects goes through a single lock in the game's memory allocator. Changing how
often the game cleans up memory didn't help either: one setting made no difference and another
made the scan much slower.

## Is it safe?

- **Your songs:** FST never writes to your Songs folder. Clone Hero itself still adds
  `song_length` to a `song.ini` that doesn't have one, as it always does.
- **Same results:** each test scan's `songcache.bin` was compared byte for byte with one from the
  unmodded game, and the Songs folder was compared before and after. With long paths on (and
  Windows' setting on), songs with very long paths are added; nothing else changes.
- **Patching:** FST checks the game build and the exact bytes at every place it changes before
  touching anything. If something doesn't match, that part switches itself off, and each shortcut
  falls back to the game's own code if anything looks unusual.
- **Online:** FST doesn't send anything the game wouldn't. Joining sends the same song-list
  messages, more per frame, and F9 in a lobby uses the game's own join-time exchange. Scores,
  profiles and settings aren't touched.
- **Frame cap:** only changes the frame limit while the game is in the background, and never
  saves it to your settings.
- **While playing:** the object and text shortcuts are also used when the game loads a chart to
  play. They do the same thing as the game's code. FST's own `.mid` and `.chart` reading is only used by the
  scan; charts you play are always read by the game.

FST isn't made by or connected to the Clone Hero team. If something seems wrong, delete the dll
and the game is back to normal.

## Credits and licence

- [Clone Hero](https://clonehero.net) is made by srylain Inc.
- [Il2CppDumper](https://github.com/Perfare/Il2CppDumper) by Perfare was used to read the game's
  structure.

FST is open source under GPL-3.0 (see `LICENSE`). All of its code is in this repo: one C++ file and one header,
with a comment on each patch explaining what the game does there and what FST does instead.

---

## For developers

### Building

You need Visual Studio 2022 (Community or Build Tools) with the C++ workload. Then:

```
build.bat
```

That gives you `winhttp.dll`. If Visual Studio isn't in the default place, change the `vcvars64.bat`
path at the top of `build.bat`.

### Where things are

- `midscan.h` and `chartscan.h`: read the facts the scan keeps from a `.mid` or `.chart` chart
  (see Reading .mid and .chart charts), with the rules they follow written at the top
- `fst.cpp`: everything else. Each patch has its own section with the game addresses it uses, the
  bytes it expects to find there, and a comment on what the original code does. Several parts
  are kept in their own files, which `fst.cpp` includes in place: `fst_prefetch.h` (reading ahead,
  the Songs snapshot, folder listings), `fst_rescan.h` (F9, requested rescans, online lobbies, the
  song-list upload), `fst_native.h` (native MD5 and the native chart step), `fst_names.h`
  (repeated names in the song cache), `fst_remember.h` (files that were read before),
  `fst_samecache.h` (not saving an unchanged song cache), `fst_highways.h`
  (highway layouts for online songs, F8), `fst_plays.h` (the play history) and
  `fst_serverlist.h` (the mouse in the server browser), `fst_songbar.h` (the frets over the song list)
- `forwards.h`: forwards every WinHTTP function to the real `winhttp.dll` in System32, so the game
  and anything else using it work as normal
- `build.bat`: builds `winhttp.dll` with MSVC (static runtime, so there's nothing else to install)

### Debug settings

- `FST_TEST_F9=30`: acts as if F9 was pressed 30 seconds after launch, for testing without a
  keyboard.
- `FST_NET_LOG=1`: `FST.log` lists every online message the game sends, by type (Checksum,
  ClientHashes, SceneStatus and so on), with the game code that sent it. That's how the online F9
  was worked out.
- `FST_COUNT_TYPES=1`: `FST.log` lists how many objects of each class the game creates from its
  pools (every 5 seconds, and after each scan). That's how the readable class names in the log
  were worked out: make a test chart with, say, exactly 7 drum fills, and see which class shows up
  7 times.

### When Clone Hero updates

All the addresses are for GameAssembly.dll in v1.1.0.6169 (timestamp `0x6b19ff4f`). For a new
version, dump the game with Il2CppDumper, find the same methods by name and shape, and update the
addresses and expected bytes in each section. Also check virtual slots and the object pool's
fields and generic-context offsets: 6169 reordered many classes' virtual slots and added a field
to the pool. FST checks them all at startup, so a wrong address
switches that part off instead of crashing the game.

Test any change by scanning with and without the mod and comparing the two `songcache.bin` files.
They should be identical.
