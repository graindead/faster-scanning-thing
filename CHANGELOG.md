# Changelog

## Unreleased

- **Faster song list upload.** Joining a server (or rescanning in a lobby) sends your song list
  about 10× faster: 30,000 songs went from about 20 seconds to about 2. Same messages, same
  order, 10 per frame instead of 1. `FST_SEND_CHUNKS` changes the number; `0` turns it off.
- The log's first line no longer repeats "(FST)".

## v1.3.0

- **F9 in online lobbies.** Press F9 on the lobby screen to rescan and send your updated song list
  to the server, so new songs show up in the shared list without leaving and rejoining. It uses
  the same exchange the game does when you join. It doesn't work in online song select, in a song
  or in the pause menu, and waits if your song list is still being sent. `FST_ONLINE_F9=0` turns
  it off.

## v1.2.0

- **No GPU spikes when alt-tabbed.** Clone Hero can render uncapped while it's in the background
  (it relies on vsync, which stops working for a covered borderless window), pinning your GPU.
  FST now caps it at 60 fps while the window isn't active and restores the game's own frame
  settings when you come back. Set `FST_BACKGROUND_FPS` to change the cap, or `0` to turn it off.

## v1.1.1

- **Readable names in the log.** `FST.log` now shows names like `NoteOnEvent` or `SetTempoEvent`
  instead of the game's scrambled class names. MIDI event names are exact; a few others are
  worked out and marked "(guessed name)".
- `FST.log` now opens correctly in PowerShell and Notepad instead of showing garbled characters.

## v1.1.0

- **New name.** FST is now Faster Scanning Thing (FST). The log file is now `FST.log`.
- **F9 to rescan.** Press F9 on the main menu or in song select to rescan your songs, the same as
  Settings > Scan Songs. The scanning screen and its progress show as usual.
- **Song list updates after F9.** Scan from song select and the list refreshes when the scan is
  done, without going back to the main menu.

## v1.0.0

First release, for Clone Hero v1.1.0.6161.

- Full scans are about 2.5× faster (102 s down to about 41 s on a 31,000-chart library), with a
  song cache that's identical byte for byte.
- Pooled objects are made directly instead of through reflection, and empty pools skip their locks.
- `song.ini` and chart files are read ahead on a background thread.
- Chart MD5s use Windows' built-in MD5.
- The `.chart` reader's text matching skips a slow generic code path.
- File timestamps for the song cache are fetched in parallel.
