# TouchWiz Next

A TouchWiz-style desktop environment (Wayland compositor on wlroots, the `libtw` toolkit in C, and its apps) for the
Samsung Galaxy Tab 3 Lite (SM-T110, "goyawifi"). It runs on Debian 13 armhf.

This repository is the **desktop environment only**. The system around it (Debian 13, the 4.19 kernel, GRUB, the image
builder) is the separate project **debian4goya**, which downloads this repository when it builds.

- No Samsung file is in this repository. Pictures, sounds and fonts are made at build time from your own GT-P3110 firmware.
- Other looks (GNOME/Phosh, Plasma) use no Samsung files at all.
- Update on the tablet: `sudo tabwiz-update` (builds from this repository).
- Details of the current release: `README-1.0-alpha5.txt`. Credits of the parts used: `CREDITS.md`.

Copyright (c) 2026 as999 (github.com/as999X), MIT License.
