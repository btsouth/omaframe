# Omaframe 0.12.0

Screenshots can now skip the finish chooser.

- **Skip the finish chooser.** Turn it on in Settings, next to Save
  screenshots automatically. A window, area or whole-display screenshot is
  copied as soon as you select it, in Raw without a frame, and saved too when
  automatic saving is on. The finish you picked in the chooser stays
  remembered for the chooser. The Screenshot copied notification
  confirms it, and clicking it opens the editor, where the finish, Pin and
  marks are still available. The chooser's Hide possible secrets prompt is
  skipped too, so look before you paste. Scrolling captures still end in the
  chooser, and a screenshot that cannot be saved or copied opens the chooser
  with its retry, so nothing is lost. The setting is off by default.
- **A key for the chooser.** Settings can bind Ctrl+Print to a screenshot that
  always ends in the finish chooser, when the key is free. Print, Alt+Print
  and Shift+Print are not changed.
- **`--direct` and `--chooser`.** `omaframe --capture --direct` skips the
  chooser for one screenshot and `omaframe --capture --chooser` always shows
  it, whatever the setting. They work with no option, `--screen`, `--repeat`
  and `--delay`, and a running Omaframe honors them.
- **Esc closes the floating editor.** In the editor that opens from the
  finish chooser or from a screenshot's notification, Esc still finishes
  text, cancels a drag, clears the selection and resets the tool first. With
  nothing left to cancel it now closes the screenshot instead of going back
  to the finish chooser. Nothing is copied, and marks you made are kept as a
  draft in History. Press F to go to the finishes; F works in the full
  editor too.
- **Fixed:** a key bound to Omaframe through a quoted path, such as
  `'/opt/bin/omaframe' --record`, was shown in Settings as the screenshot
  key.
- **Fixed:** after resuming a draft, or reopening a screenshot made with
  another finish, changing the padding or aspect saved that finish as the
  one new screenshots start from. A screenshot now keeps its own finish
  while it is open, and only a finish you pick is remembered.

The package is built against Omarchy stable. It was installed fresh and as an
upgrade from 0.11.2 on the stable, rc and edge channels, and used in isolated
Omarchy desktops on stable (Hyprland 0.56.2, Qt 6.12.0) and edge
(Hyprland 0.57.2, Qt 6.12.1): a direct screenshot, the chooser, the editor,
F and Esc. CI ran the nineteen headless suites on both Omarchy stable and
current Arch. Clicking the notification of a direct screenshot is covered by
tests, not by a run on a real desktop.

Update through `omarchy update` or `sudo pacman -Syu`, then reopen Omaframe.
Existing captures, settings and drafts are preserved.
