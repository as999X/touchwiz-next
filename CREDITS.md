# Credits and original projects

**TouchWiz Next** (formerly TabWizDE; the compositor, libtw and the apps in this repository: the desktop environment only) is
Copyright (c) 2026 as999 (github.com/as999X), under the MIT License (see `LICENSE`). Keep that notice and credit the author.

The parts below are other people's work and keep their own licenses:

| Part | Project | License |
|---|---|---|
| Kernel (and `kernel/zImage-419`, `kernel/modules-*`, built from it) | [samsung-goya/android_kernel_samsung_goyawifi](https://github.com/samsung-goya/android_kernel_samsung_goyawifi), branch `ack-linux-4.19`, commit `fff6a2c` (Android Common Kernel 4.19) | GPL-2.0 |
| UEFI firmware | [samsung-goya/edk2-goyawifi](https://github.com/samsung-goya/edk2-goyawifi), commit `84bfb5f`, on [TianoCore EDK2](https://github.com/tianocore/edk2) `edk2-stable202508.01` | BSD-2-Clause-Patent |
| Camera for all programs | [umlaeute/v4l2loopback](https://github.com/umlaeute/v4l2loopback) | GPL-2.0 |
| Base system | [Debian 13 "trixie"](https://www.debian.org) armhf | various free licenses |
| Compositor library | [wlroots](https://gitlab.freedesktop.org/wlroots/wlroots) | MIT |
| J2ME | [freej2me-plus](https://github.com/TASEmulators/freej2me-plus) | GPL-3.0 |
| Touch overlays | [libretro common-overlays](https://github.com/libretro/common-overlays) | CC BY 4.0 |
| Wallpapers | Unsplash photographers (see `data/wallpapers/CREDITS.txt`, `data/lockdepth/CREDITS.txt`) | Unsplash License |
| Desktops offered | Phosh, Lomiri (UBports), XFCE, Cinnamon, KDE Plasma, LXQt, LXDE, MATE, GNOME, and the experimental mobile ones Plasma Mobile and Sxmo — from Debian | various |

The TouchWiz look is drawn from the user's own GT-P3110 (Android 4.0.4) firmware at build time; no Samsung file is
distributed. Cheip OS (cheipstudio-cmyk/cheip-os) was used in 1.0 alpha and alpha 2 and is no longer part of TouchWiz Next.
No Android layer or emulator is included.
