# Omaframe 0.12.1

A performance and responsiveness release across capture, editing, export,
History, video review, scrolling capture and OCR.

- **Faster screenshot startup and multi-monitor freeze.** Displays are now
  captured concurrently over a single Wayland display connection instead of
  connecting and waiting per monitor. Window and cursor queries talk directly
  to Hyprland's IPC socket when available, the selection overlay component is
  reused across displays, and startup draft and cleanup scans are deferred off
  the capture hot path.
- **Smoother editor previews and faster export.** Frame edge inspection and
  drop-shadow blurring now run directly on scanlines and alpha-only buffers,
  preview renders cache edited inputs across style, padding and aspect changes,
  style switches skip regenerating finish thumbnails, and queued slider-drag
  renders cancel early. Timed draft autosave moves off the GUI thread, OCR
  runs on its own worker pool so it cannot delay a finish save, and PNG export
  encodes once in memory with lighter lossless compression while overlapping
  clipboard copy with the optional private original backup.
- **Snappier History browsing.** Entry keys and timestamps are precomputed
  during folder scans, image draft previews are composed at thumbnail size and
  cached privately on disk, search is debounced without flashing thumbnails
  blank, visible-row probing does far less work while scrolling, single-item
  deletions update the list in place, and pinning a saved screenshot decodes
  off the GUI thread.
- **Faster video review, recording setup, scrolling capture and OCR.** Video
  filmstrip generation uses a sliding worker queue instead of lockstep waves,
  video blur shaders load only for visible blur marks, trim drags avoid
  re-serializing unchanged marks and cuts, recording setup probes run in
  parallel, scrollbar detection uses direct scanline reads, and OCR overlaps
  band process startup with direct PGM output.

The package is built against Omarchy stable. CI ran the nineteen headless test
suites and thirty-seven OCR pattern checks on both Omarchy stable and current
Arch.

Update through `omarchy update` or `sudo pacman -Syu`, then reopen Omaframe.
Existing captures, settings and drafts are preserved.
