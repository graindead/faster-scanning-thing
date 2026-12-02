# Changelog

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
