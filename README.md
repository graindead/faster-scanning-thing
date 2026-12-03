# Faster Scanning Thing (FST)

> [!IMPORTANT]
> **AI disclosure:** Faster Scanning Thing is written with an AI model (Anthropic's Claude, through Claude Code).
> Every change is tested against the unmodded game before release.

Faster Scanning Thing (FST for short) is a small mod that makes Clone Hero's song scan faster.
On my 31,000-chart library a full scan went from about **102 seconds to about 41**. The song list
Clone Hero builds at the end is exactly the same as without the mod, byte for byte.

It also adds a hotkey: press **F9** on the main menu, in song select or in an online lobby to
rescan your songs,
without going into Settings, and it stops the game from maxing out your GPU while it's alt-tabbed.

It's a single file, `winhttp.dll` (about 230 KB, Windows). There's no installer: put it in your
Clone Hero folder and that's it.

## Install

1. Download `winhttp.dll` from the [latest release](../../releases/latest).
2. Put it in your Clone Hero folder, next to `Clone Hero.exe`.
3. Start Clone Hero. The next scan is the quick one.

To check it's running, look for `FST.log` next to the dll. It lists what got switched on
and, after a full scan, how long it took.

To uninstall, delete `winhttp.dll` (and `FST.log` if you like).

The dll isn't code-signed, so Windows or your antivirus might be wary of it. If you'd rather not
trust a download, the source is all here and building it takes one command (see below).

## F9 to rescan

Press F9 on the main menu or in song select and Clone Hero rescans your songs, exactly like
Settings > Scan Songs > Yes. The usual scanning screen comes up with its progress. If you started
it from song select, the list updates when the scan is done, so new songs show up without going
back to the main menu.

It only works while Clone Hero is the focused window, the main menu or song select is on screen,
and no scan is already running. Otherwise F9 does nothing.

### In an online lobby

F9 works in an online lobby too, so you can add songs mid-session without leaving the server.
Press it on the lobby screen and Clone Hero rescans, then sends your updated song list to the
server, which works out the shared song list again. It's the same exchange that happens when you
join, just without leaving and rejoining.

Online, F9 only works on the lobby screen: not in online song select, not in a song and not in
the pause menu. If your song list is still being sent to the server (right after joining, for
example), F9 waits: try again once it's done. If a rescan didn't change anything, nothing is sent.

To turn the online part off, set `FST_ONLINE_F9=0` before starting the game.

### Faster song list upload

When you join a server (or rescan in a lobby), Clone Hero sends the server your song list, 50
songs at a time, one batch per frame. The lobby only updates about 30 times a second while
this is happening, so a 30,000-song library took about **20 seconds** to send. FST sends 10
batches per frame instead, so the same list goes up in about **2 seconds**. The server gets the
same messages in the same order, just sooner.

To change how many batches go per frame, set `FST_SEND_CHUNKS` (for example `1` for the game's
own pace). `0` turns this off.

## No more GPU spikes when you alt-tab

Clone Hero has a bug, with or without mods: if you alt-tab out of the game (especially in
borderless fullscreen), it can start drawing frames as fast as your graphics card allows, and your
GPU sits at 90%+ while you're doing something else.

It happens because the game turns vsync on and the frame limit off when it pauses, and expects
vsync to hold it back. A borderless window that's covered by another window doesn't wait for
vsync, so nothing limits it.

FST caps the game at 60 fps while it isn't the active window (on the menus, in song select and in
the pause menu, which is where you end up after alt-tabbing out of a song). When you click back
in, it puts the game's own frame settings back exactly as they were.

To pick a different cap, set `FST_BACKGROUND_FPS` (for example `30`) before starting the game.
`0` turns this off.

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
one is built, so they can't mix, and the server's answer is the same: in testing it answered for
all 30,342 songs either way, it just arrived 18 seconds sooner.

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
- **Nothing else:** apart from the F9 rescan and the background frame cap, it doesn't touch
  scores, profiles, settings or anything online. In an online lobby, F9 sends your song list the
  same way the game does when you join, and your song list goes up faster (same messages, fewer
  frames); nothing else is sent differently. The frame cap only changes the frame limit while
  the game is in the background and never saves anything to your settings. The object and text
  shortcuts are also used when the game loads a chart to play it. They do the same thing the game
  did, just quicker.

FST isn't made by or connected to the Clone Hero team. If something seems wrong, delete the
dll and the game is back to normal.

## Performance

Full scans on the same 31,000-chart library, run one after the other on the same PC:

| | Scan time |
|---|---|
| Clone Hero on its own | 102 s |
| With FST | 40–44 s |

Your numbers depend on your library and PC. A library on a slow hard drive gains less from the
reading-ahead part, but everything else still applies.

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
