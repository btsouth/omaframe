# Omaframe 0.13.0

Framed video editing, animated zooms, live recording audio controls, a corner
Finish Card after screenshots, and Export for AI bundles.

- **Framed video, visual Frame panel and export sizing.** Open the new right-hand
  **Frame** panel (`F` or `1` to `9`) in the video editor to preview all finishes
  on your clip, adjust padding up to 22%, pick a canvas ratio (`Auto`, `1:1`,
  `16:9`, `4:3`, `9:16`), cap resolution at 1080p, or target under 10 MB
  (Discord/GitHub) or 25 MB (email/X). Webcam overlays now support Circle,
  Squircle and Rounded masks plus horizontal mirror, and **Screenshot frame**
  sends any paused frame straight to the screenshot editor.
- **Zoom regions, smart zoom suggestions, Spotlight and richer marks.** Press
  `Z` in the video editor to draw smooth animated zoom regions (`V` previews
  them), or click **Suggest zooms** to propose zoom regions from the recorded
  Wayland pointer path. Both screenshot and video editors gain **Spotlight**
  (`S`) to dim everything outside a focus region, plus curved and double-headed
  arrows.
- **Separate audio tracks, live mute and silence cuts.** Turn on **Keep voice
  and computer sound on separate tracks** in recording options to mix mic vs.
  computer sound with one slider, inspect the timeline audio waveform, and
  remove pauses in one undoable click with **Silences**. While recording, click
  the aligned **Mic** or **Sound** meter rows under Stop (or run
  `omaframe --toggle-recording-mic` / `--toggle-recording-sound`) to mute or
  unmute only Omaframe's capture stream without muting your speakers, mic or
  other apps.
- **Export for AI (AREC 1.4).** Toggle **For AI** (`A` on the recording bar, or
  **Prepare for AI agent** in options) to capture mic + pointer path and
  highlight **Export for AI** (`Ctrl+Shift+E`) when you stop. Export writes a
  local `0700` [AREC 1.4](https://arecformat.org/spec) bundle with redacted
  keyframe JPEGs, detail crops, cursor telemetry, an optional strictly local
  Whisper transcript (`voxtype` or `whisper-cli`), and OCR secret checks with
  clickable playhead jump chips before copying the path to your clipboard.
- **Floating Finish Card, refreshed finishes and screenshot upgrades.** Quick
  screenshots now show a non-focus-stealing corner **Finish Card** (toggleable
  under Settings -> After a capture is copied) to drag straight into apps,
  switch finishes, pin, hide secrets or reopen in the editor. Finishes now
  include **Desktop** (your blurred Omarchy wallpaper) and **Ember**, with
  legacy settings migrated automatically. Direct screenshots can keep your last
  finish, the Finish Chooser supports arrow and `<`/`>` keys, `Ctrl+V` /
  `--clipboard` imports clipboard images, Highlight (`H`) snaps to OCR text
  lines, `Shift+T` copies text from a dragged region, pins show a top-right
  hover close button (`Ctrl+W` also closes), and pressing Print Screen while
  editing a video or image runs a detached screenshot so your open editor stays
  untouched.

The package is built against Omarchy stable. CI ran the nineteen headless test
suites and thirty-seven OCR pattern checks on both Omarchy stable and current
Arch, and the package was verified on Omarchy stable, rc and edge.

Update through `omarchy update` or `sudo pacman -Syu`, then reopen Omaframe.
Existing captures, settings and drafts are preserved.
