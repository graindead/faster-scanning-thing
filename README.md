# Faster Scanning Thing (FST)

> [!IMPORTANT]
> **AI disclosure:** Faster Scanning Thing is written with an AI model (Anthropic's Claude, through Claude Code).
> Every change is tested against the unmodded game before release.

Faster Scanning Thing (FST for short) is a small mod for Clone Hero that makes the slow parts of
dealing with a big song library less slow. It's one file, `winhttp.dll` (about 260 KB, Windows).
There's no installer: put it in your Clone Hero folder and that's it.

## Features

- **Faster song scans.** About 2.5× faster, with exactly the same song list at the end.
- **F9 to rescan.** On the main menu, in song select or in an online lobby, no trip to Settings.
- **Faster online joins.** Your song list goes up to the server about 10× faster.
- **No GPU spikes when alt-tabbed.** The game stops drawing as fast as it can in the background.

## Install

1. Download `winhttp.dll` from the [latest release](../../releases/latest).
2. Put it in your Clone Hero folder, next to `Clone Hero.exe`.
3. Start Clone Hero. The next scan is the quick one.

To check it's running, look for `FST.log` next to the dll. It lists what got switched on
and, after a full scan, how long it took.

To uninstall, delete `winhttp.dll` (and `FST.log` if you like).

The dll isn't code-signed, so Windows or your antivirus might be wary of it. If you'd rather not
trust a download, the source is all here and building it takes one command (see below).

## Faster song scans

Clone Hero scans your songs one folder at a time, and spends a lot of that time on busywork:
looking things up through reflection, locking empty lists, waiting on the disk, and a slow MD5.
FST makes those steps cheaper without changing what the scan does or the order it does it in.
The `songcache.bin` it ends up with is identical, byte for byte, to the one the unmodded game
writes.

Full scans of a 31,000-chart library, one after the other on the same PC:

| | Scan time |
|---|---|
| Clone Hero on its own | 102 s |
| With FST | 40–44 s |

Your numbers depend on your library and PC. A library on a slow hard drive gains less from the
reading-ahead part, but everything else still applies. The details are under
[How it works](#how-it-works).

## F9 to rescan

Press F9 on the main menu or in song select and Clone Hero rescans your songs, exactly like
Settings > Scan Songs > Yes, with the usual scanning screen. If you started it from song select,
the list updates when the scan is done, so new songs show up without going back to the menu.

In an online lobby, F9 rescans and then sends your updated song list to the server, which works
out the shared song list again. It's the same exchange that happens when you join, so you can add
songs mid-session without leaving and rejoining. If nothing changed, nothing is sent.

F9 only does something when Clone Hero is the focused window and no scan is running, and only
on these screens:

| | Works on |
|---|---|
| Offline | main menu, song select |
| Online | the lobby screen (not online song select, not in a song, not the pause menu) |

If your song list is still being sent to the server (right after joining, say), F9 waits: try
again once it's done.

## Faster online joins

When you join a server, Clone Hero sends it your whole song list, 50 songs per frame. While that's
happening the lobby only runs about 30 frames a second, so a big library takes a while, and the
shared song list isn't worked out until it's done. FST sends 10 batches per frame instead. The
server gets the same messages in the same order, just sooner.

Sending a 30,000-song list, on a private server and an official one:

| | Upload time | Frames |
|---|---|---|
| Clone Hero on its own | 20.4 s | 608 |
| With FST | 2.0 s | 61 |

The server answered for every song either way. This also speeds up the upload after an F9
rescan in a lobby.

## No GPU spikes when alt-tabbed

Clone Hero has a bug, with or without mods: alt-tab out of the game (especially in borderless
fullscreen) and it can start drawing frames as fast as your graphics card allows, so your GPU sits
at 90%+ while you're doing something else. The game turns vsync on when it pauses and expects that
to hold it back, but a covered borderless window doesn't wait for vsync, so nothing does.

FST caps the game at 60 fps while it isn't the active window (on the menus, in song select and in
the pause menu, which is where you end up after alt-tabbing out of a song). When you click back
in, the game's own frame settings go back exactly as they were. Nothing is saved to your settings.

## Settings

Everything is on by default. To change something, set one of these environment variables before
starting the game:

| Variable | Default | What it does |
|---|---|---|
| `FST_ONLINE_F9` | on | `0` turns off F9 in online lobbies |
| `FST_SEND_CHUNKS` | `10` | song-list batches sent per frame online; `1` is the game's own pace, `0` turns it off |
| `FST_BACKGROUND_FPS` | `60` | frame cap while alt-tabbed; `0` turns it off |

## Which Clone Hero

FST is made for **Clone Hero v1.1.0.6161** on 64-bit Windows, which is the current version.

It patches the game in a handful of exact places, so it checks first that it's looking at the
build it was written for. When Clone Hero updates, FST notices, writes a line in its log
and stays off. The game runs completely normally, and FST will need an update to match.

## How it works

When Clone Hero scans, it goes through your song folders one at a time on a single thread. For
each one it reads `song.ini`, reads the chart, works out the note counts and difficulties,
fingerprints the chart with MD5, and at the end saves everything to `songcache.bin`.

I ran the scan under a profiler to see where the time actually goes, and found a few spots where
the game does far more work than it needs to. FST doesn't change what the scan does or the
order it does it in. It makes those steps cheaper.

**Making objects without reflection.** While reading a chart, the game creates hundreds of millions
of small short-lived objects (about 250 million on my library). It hands them out from an object
pool, and when the pool is empty it makes a new one with `Activator.CreateInstance`, which looks
the type up through reflection every time. That alone was about 38% of the scan. FST makes
the object directly instead, running the same constructor. The first object of each type still
goes the slow way, so FST can check it gets exactly what the game would have.

**Skipping locks on empty pools.** Before making a new object, the pool locks this thread's spare
list to look for one to reuse, then locks another thread's list. During a scan those lists are
nearly always empty. Only the owning thread ever adds to its list, so FST checks the count
first and skips the lock when there's nothing there. When there is something to reuse, the
game's own code handles it.

**Reading files ahead.** Opening and reading `song.ini` and the chart for every song kept the scan
waiting on the disk. A background thread now reads those files a little ahead of the scan, in the
same order, and the game gets the same bytes from memory. Each file is handed over once, and
anything that wasn't read ahead is read by the game as usual. `song.ini` is still decoded by the
game's own code.

**Faster MD5.** Each chart's fingerprint is now worked out by Windows' built-in MD5, which is much
quicker than the game's. Usually it's already done by the time the game asks, because the
background thread hashes the files it reads. FST only uses that result after checking the
bytes the game wants hashed are identical. The very first one is checked against the game's own
MD5 too, and if they ever differed, FST would go back to the game's.

**Faster text matching in .chart files.** The `.chart` reader checks the start of every line with
`StartsWith`. In this build of the game that runs through slow code written to handle any data
type. For text it's just a length check and a byte comparison, so FST does that directly.

**Saving the cache.** After the scan, the game checks when each song's `song.ini` and chart were
last changed, about 60,000 checks one after another. FST does all of them at once on a few
threads just before that step starts, and hands the answers over as the game asks.

**The F9 hotkey.** FST watches for F9 from the game's menu code, once per frame. When you
press it, it runs the same three steps the Settings menu's Yes button does: start the scan,
show the scanning screen, and wait for it to finish. In an online lobby, the scan also updates
the fingerprint of your song list. When it changed, FST resets the game's song-sync state to how
it is on a fresh join and calls the game's own code that sends that fingerprint. The server asks
for the full list, the game sends it, and the server updates the lobby.

**Sending the song list.** While the list is going up, the lobby's update code calls a small
function each frame that sends the next 50 songs. FST swaps that function for one that calls the
game's own sender up to 10 times per frame. Each message is written out in full before the next
one is built, so they can't mix. In testing the server answered for every song either way.

### Things that didn't work

My first try was to split the scan across all CPU cores. It was slower (139 seconds with 14
threads), because every one of those 250 million objects goes through one lock in the game's
memory allocator. More threads just queued up behind it. It's why FST speeds up the work the
scan does instead of spreading it out.

Tuning how often the game cleans up memory didn't help either. One setting made no difference and
another made the scan three times slower.

## Is it safe?

- **Your songs:** FST never writes to your Songs folder. Clone Hero itself still adds
  `song_length` to a `song.ini` that doesn't have one, the same as it always does.
- **Same results:** every test scan's `songcache.bin` was compared byte for byte with one from the
  unmodded game, and they matched. The Songs folder was compared before and after too.
- **Careful patching:** FST checks the game build and the exact bytes at every spot it
  changes before touching anything. Each speedup switches itself off on its own if something
  doesn't match, and every shortcut falls back to the game's code if anything looks unusual.
- **Nothing else:** apart from the F9 rescan and the background frame - **Online:** FST doesn't send anything the game wouldn't. Joining sends the same song-list
  messages as always, just more per frame, and F9 in a lobby uses the game's own join-time
  exchange. Scores, profiles and settings aren't touched.
- **Frame cap:** only changes the frame limit while the game is in the background, and never
  saves anything to your settings.
- **While playing:** the object and text shortcuts are also used when the game loads a chart to
  play it. They do the same thing the game did, just quicker.

ems wrong, delete the
dll and the game is back to normal.

## Open source

FST is open source under GPL-3.0. All of its code is in this repo: one C++ file with a comment
on every patch explaining what the game does there and what FST does instead.

## Credits and licence

- [Clone Hero](https://clonehero.net) is made by srylain Inc. FST only speeds up what the game
  already does.
- [Il2CppDumper](https://github.com/Perfare/Il2CppDumper) by Perfare was used to read the game's
  structure.

FST is licensed GPL-3.0 (see `LICENSE`).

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

- `fst.cpp`: everything. Each speedup has its own section with the game addresses it uses,
  the bytes it expects to find there, and a comment on what the original code does
- `forwards.h`: forwards every WinHTTP function to the real `winhttp.dll` in System32, so the game
  and anything else using it work as normal
- `build.bat`: builds `winhttp.dll` with MSVC (static runtime, so there's nothing else to install)

To try the hotkey without a keyboard, set `FST_TEST_F9=30` before starting the game and
FST acts as if F9 was pressed 30 seconds after launch.

Set `FST_NET_LOG=1` and `FST.log` lists every online message the game sends, by type (Checksum,
ClientHashes, SceneStatus and so on), with the game code that sent it. That's how the online F9
was worked out.

Set `FST_COUNT_TYPES=1` and `FST.log` also lists how many objects of each class the game creates
from its pools (every 5 seconds, and after each scan). That's how the readable class names in the
log were worked out: make a test chart with, say, exactly 7 drum fills, and see which class shows
up 7 times.

### When Clone Hero updates

All the addresses are for GameAssembly.dll in v1.1.0.6161 (timestamp `0x6af745a7`). For a new
version, dump the game with Il2CppDumper, find the same methods by name and shape, and update the
addresses and expected bytes in each section. FST checks them all at startup, so a wrong
address switches that speedup off instead of crashing the game.

Test any change by scanning with and without the mod and comparing the two `songcache.bin` files.
They should be identical.
