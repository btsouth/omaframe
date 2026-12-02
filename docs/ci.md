# Continuous integration

The [CI workflow](../.github/workflows/ci.yml) runs on pull requests, pushes
to `main`, and manual dispatch. It uses a disposable Arch Linux container on
a GitHub-hosted runner, builds the app and every test binary, and checks the
CMake install layout and desktop entry. It uploads CTest results and the test
log, including when tests fail. It does not publish packages or releases.
It runs twice: once on Omarchy's stable mirror, which releases build against,
and once on current Arch to catch newer Qt early.

Nineteen CTest suites have the `headless` label:

| Suite | Coverage |
| --- | --- |
| quick-copy | Finish chooser actions, clipboard-only copies, failure retry and guards for busy, empty or cancelled captures |
| pins | Pin placement over the captured area, zoom, corner resize, edge limits and the pin list |
| capture-request | Capture command lines and requests to a running Omaframe: delays, the finish chooser overrides and rejected combinations |
| navigation | Unsaved-edit decisions, repeated commands, save completion, failed-save retry and cancellation |
| recording | Recorder lifecycle, readiness, pause/resume, failure handling, stop placement and shortcut setup that preserves custom bindings, with stub tools |
| displays | Display geometry, window targets and powered-off display filtering from fixtures |
| renderer | Finishes, edge room, original scrollbar widths at multiple capture lengths and edge orientations, annotations and output dimensions |
| theme | Color parsing, fixture themes and theme-change handling |
| video-marks | Timed marks, cuts, crop, camera composition, draft restoration and looping GIF export using FFmpeg fixtures |
| video-pane | Real QML edit restoration, timing-handle drags, cancellation and undo/redo |
| webcam | Bounded FFmpeg camera encoding, pause-aware timestamps, aspect ratio and encoder failures using fixture frames |
| scroll-capture | Alignment, repeated content, full-width headers and footers, scrollbar cleanup and preservation of textured edges, automatic/manual handoff, interruptions and image-size limits |
| scroll-studio | Control placement, tall-image previews, draft validation, result handoff and shutdown with active preview jobs |
| snap | Shift angle snapping and shape constraints in screen pixels, crops, tall images, zoom, readouts and draft round trips |
| delay | Delay timer requests, countdown states, cancellation, compositor dismissal through a fake transport and the Shift+Print shortcut |
| history | History folder scanning, draft links and previews, thumbnails, recording publication and crash recovery |
| audio-levels | Meter level math, states and stream lifecycle for every surface and recorder state, with a fake backend |
| audio-meter-ui | Meter layout in the capture bar, recording control and Options |
| file-picker | System file chooser requests, filters, start folders, window export and the fallback dialog |

Qt GUI tests in this group use CTest's offscreen setting. No compositor,
session bus or GPU capture is required. The theme suite's installed Omarchy
theme collection case skips when that collection is absent; its fixture
cases still run.

A separate step runs the OCR suite's deterministic pattern and TSV parsing
cases, including positive matches, near misses, split tokens and private key
bodies. It saves a separate JUnit report. Full Tesseract recognition of rendered
text depends on the desktop's system fonts and runs in the local suite, not
hosted CI. No recognition assertions are removed from that suite.

The `pipelines` suite has the `desktop` label because it exercises native
Wayland capture and clipboard handoff. It is not run in hosted CI. The
`audio-pulse` suite has the `audio-server` label and starts a private
PulseAudio server with synthetic sources (`tests/run-audio-pulse.sh`). Run the
other suites locally inside omabox:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build -j 3
omabox run --net isolated -- ctest --test-dir build --output-on-failure
```

The scrolling browser smoke uses its own omabox, Chromium and ImageMagick:

```sh
python tests/scrolling-e2e.py /absolute/path/to/build/omaframe
```

It checks the full selected width, every row and the complete scrollbar gutter
in a saved 60-row page, keeps fixed headers and footers once, and checks early finish, cancellation, annotations near the bottom,
crop, exact undo and reopening. Screenshots and exports stay in its temporary
evidence directory. This desktop smoke is separate from hosted CI.

To reproduce the hosted test selection inside the isolated desktop:

```sh
omabox run --net isolated -- ctest --test-dir build -L headless --output-on-failure --no-tests=error
omabox run --net isolated -- env QT_QPA_PLATFORM=offscreen ./build/ocr-tests \
  findsEachKind ignoresNearMisses joinsTokensOcrSplit \
  hidesAWholePrivateKey findsAKeyBodyWithoutItsHeader readsTesseractTsv
```

A passing CI run establishes build and fixture-test results. It does not
establish real GPU recording, microphone quality, physical camera acquisition
or physical monitor behavior.
Those configurations do not require owner-run acceptance before release;
reports from users guide targeted fixes.
