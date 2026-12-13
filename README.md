# TouchWiz Next

A TouchWiz-style desktop environment (Wayland compositor on wlroots, the `libtw` toolkit in C, and its apps) for the
Samsung Galaxy Tab 3 Lite (SM-T110, "goyawifi"). It runs on Debian 13 armhf.

This repository is the **desktop environment only**: the compositor, libtw, the apps, the looks and the translations.
Nothing here is specific to one device or one distribution, so it can be ported elsewhere.
- **[goya-system](https://github.com/as999X/goya-system)**: what makes Debian run on the SM-T110 (firmware, display,
  touch, memory, the fixes file, the login/session glue). TouchWiz Next calls a few of its commands by name
  (`tabwiz-desktops`, `tabwiz-setup-helper`, `tabwiz-sys`, `tabwiz-update`, `goya-session`): a port provides its own.
- **debian4goya** (private): the image builder. It downloads both repositories when it builds.

- No Samsung file is in this repository. Pictures, sounds and fonts are made at build time from your own GT-P3110 firmware.
- Other looks (GNOME/Phosh, Plasma) use no Samsung files at all.
- Update on the tablet: `sudo tabwiz-update` (goya-system, then this repository, built on the tablet).
- Details of the current release: `README-1.0-alpha5.txt`. Credits of the parts used: `CREDITS.md`.

Copyright (c) 2026 as999 (github.com/as999X), MIT License.
