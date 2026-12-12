TouchWiz Next 1.0 alpha 5 — Galaxy Tab 3 Lite (SM-T110), Debian 13
====================================================================
(TouchWiz Next was called TabWizDE until alpha 4; the commands keep their tabwiz-* names.)

BUILD (on your PC, Fedora): this is the job of the debian4goya tool (a separate, private repository: the build tool).
  This repository (touchwiz-next) is only the desktop environment; debian4goya downloads it by itself.
  python3 debian4goya-builder.py                 a window (firmware, card and/or image, password, desktops, programs)
  sudo bash debian4goya.sh --image debian4goya.img MOT-P3110XWBLH3-....zip   an image file to write later
  A build that stops can be continued: run the same command again. Ready images: the debian4goya-releases repository.
  You need the stock firmware of the Galaxy Tab 2 7.0 Wi-Fi (GT-P3110, Android 4.0.4); the TouchWiz pictures, sounds
  and fonts are taken from it at build time. No Samsung file is part of TouchWiz Next.

THE IMAGE
  Two partitions: GOYAEFI (256 MB: GRUB, kernel, device tree) and goyaroot (the system, + 300 MB; it grows to the
  whole card at the first start). New: the image is compressed hard: debian4goya.img.xz (xz -9e; the free space is
  zeroed first, so it packs to a fraction). Write it with balenaEtcher or Rufus as it is, or:
    xz -dc debian4goya.img.xz | sudo dd of=/dev/sdX bs=4M conv=fsync status=progress
  TABWIZ_COMPRESS=zstd (faster) or none; TABWIZ_KEEP_IMG=1 keeps the uncompressed file too. Needs: zerofree, xz.
  An image you build holds the Samsung files of YOUR firmware: it is for you, do not share it.

FIRST START: the setup screen (new look)
  Drawn with the Samsung Setup Wizard pictures of your firmware (the water background, the Samsung GALAXY logo, the
  tablet's buttons and fields) and the sizes of its tablet layouts. It opens like Windows XP's welcome (out of black,
  the logo grows in, "Welcome" slides in) with Samsung's "Over the horizon"; the speaker at the top right stops the
  music on every page. Pages fade and slide like XP's setup: Language -> Wi-Fi -> Date and time -> Desktops -> Finish.
  It comes back at every start until Finish. Nothing else can be opened meanwhile (no bar, gestures or home screen);
  if the setup closes it opens again.

UPDATING
  On the tablet: Settings > About device > Update everything (or: sudo tabwiz-update): Debian (system, desktops,
  programs) and TouchWiz Next from its GitHub repository, built on the tablet. The repository is github.com/as999X/touchwiz-next
  (update-repo.conf) or taken from a git clone; else /etc/tabwiz/update.conf: REPO=https://...
  From the PC: sudo bash debian4goya-install.sh on the card (now also installs every Debian update;
  TABWIZ_UPGRADE=0 skips that).

TRY IT ON THE PC (no tablet)
  bash tools/touchwiz-next-preview.sh --fw ~/Downloads/MOT-P3110XWBLH3-....zip   (the first time; no sudo)
  bash tools/touchwiz-next-preview.sh [--portrait] [--setup] [--app goya-settings]
  TouchWiz Next in a 1024 x 600 window, in a Debian 13 container (podman) on your PC's own kernel: the tablet's
  Debian, wlroots, GTK and GStreamer, with your firmware's pictures. The mouse is the finger. Your code changes are
  built again at every start. Missing: the tablet's hardware (Wi-Fi, battery, rotation sensor, its GPU).

CHANGES SINCE ALPHA 4
- Fixed (the main fault of alpha 4): the setup screen ran as greetd's login-screen session. That session gets no
  Wi-Fi or restart rights, and closing the setup left the whole desktop open without a password (so "Log out" came
  back to the home screen). It is greetd's initial_session again (a normal login), locked down; Log out leads to the
  login screen.
- Fixed: the "Memory" question stayed after its app was closed from the recent apps.
- Fixed: the Samsung pictures: a phone copy (land-mdpi) no longer replaces the tablet copy (sw600dp), as Android
  picks them (the setup logo, some clock widgets). The firmware import takes the ringtones too.
- Fixed: the time zone list can never stay empty (zone files when timedatectl is not there); a duplicated block
  in the window placement; sorting of empty lists (found with AddressSanitizer).
- New: Settings > Display > Transition > "One UI 8 / 9": the app grows out of its icon on a spring while the home
  screen steps back, and flies back into it (also with the gesture); the window waits for the animation to end.
- New: lower resolution per app (Settings > Display > Lower resolution: full, 75 %, 50 %): the app draws fewer pixels
  (less memory and work), shown full size; touches and menus follow; it changes at once. The "Memory" question offers
  it too (you decide). Everything in such an app looks bigger and a little softer.
- New: Settings > Memory > Compressed swap (zram): size 100-400 % of the RAM (300 % by default) and the compression
  (zstd / lz4 / lzo); the processor is mostly idle, so packing memory is cheap.
- Renamed: TabWizDE -> TouchWiz Next (what you see: login screen, start menu, apps, builder, README).
- The build: a test of every step under GCC 14 + wlroots 0.18.2 (Debian 13's versions): no warning, no error.

LICENSE: MIT, Copyright (c) 2026 as999 (github.com/as999X) (LICENSE). Other projects keep their licenses: CREDITS.md.

TESTED HERE (not on the tablet): the desktop and every app built with Debian 13's compiler and wlroots and run on a
virtual screen with the Samsung files: the setup screen (both orientations, every page, the lock-down), the One UI
animation, lower resolution (touches, menus, switching while running, rotation), the Memory question, Settings;
all apps started under AddressSanitizer. NOT TESTED: the real build of a card, the tablet itself (Wi-Fi, restart,
sound of the setup music), tabwiz-update and publish-github.sh against GitHub.
STILL OPEN: rotation sensor, Lomiri keyboard in TouchWiz Next's apps, Chromium, rounded corners in the One UI
animation (wlroots 0.18 cannot draw them).
