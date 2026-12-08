# SoleView

SoleView is an open-source Windows image viewer with folder navigation, two-page spreads, EXIF inspection, and batch conversion. Built with C++ and Qt 6 under the MIT license.

[![CI](https://github.com/xdsT2/soleview/actions/workflows/ci.yml/badge.svg)](https://github.com/xdsT2/soleview/actions/workflows/ci.yml)
[![Download](https://img.shields.io/github/v/release/xdsT2/soleview?include_prereleases&label=download)](https://github.com/xdsT2/soleview/releases)

[简体中文](README.md) | **English**

> **Windows x64 downloads** · Choose the installer or portable ZIP from the [latest release](https://github.com/xdsT2/soleview/releases/latest). Extract and run the portable version without installing Qt.
> **Website**: [https://xdst2.github.io/soleview/](https://xdst2.github.io/soleview/) · **QQ Group**: `1134122173`

> **0.8.2** is now available: Live Photo playback with frame-by-frame browsing and save-a-frame (optional extension); giant-image cold-open roughly 3× faster (single-pass PNG pipeline + static zlib-ng + table-driven fast CRC32 + multi-core concurrent block reads) with a new cold-open progress hint; a four-tier "performance budget" in Settings (Low / Medium / High / Unlimited, tied to the default cache size — full 1:1 direct render within budget, seamless fallback to low-memory streaming beyond it); on-disk giant-image tiles now read asynchronously in the background, removing stalls during fast pan/zoom; and fixes for the tiled-TIFF multi-core read-block handle-pool race, permanent GPU canvas downgrade on images over 16384 px on one side, edit-state overwrite during background layer building, dead mouse clicks on the context-menu Close Window / Quit items plus the menu's bottom black band, and the large black border on the right/bottom of Sony Lossless ARW and similar RAW files. See the [changelog](CHANGELOG.md) and [v0.8.2 release notes](https://github.com/xdsT2/soleview/releases/tag/v0.8.2).

![SoleView main window: top strip and bottom control capsule floating over the photo](docs/screenshots/01-main.webp)

> Most documentation is currently written in Chinese. This page mirrors `README.md`;
> for what is implemented and what is still missing
> see [ROADMAP.md](ROADMAP.md). Testing entry points (`--smoke` / `--probe`) and
> architecture trade-offs are in [ARCHITECTURE.md](ARCHITECTURE.md).

This is a from-scratch rewrite and contains no third-party proprietary code or binaries.
Its feature scope and architectural understanding came from reverse-engineering the installer of
Honeyview (a discontinued free viewer by Bandisoft) — but the two are separate works:
SoleView is an original implementation.

## Screenshots

Every screenshot is rendered by SoleView itself (not captured from the screen). Click one to see it
full size.

| Browsing & viewing | Effects & configuration |
|:--:|:--:|
| [![Thumbnail browser](docs/screenshots/02-thumbnails.webp)](docs/SCREENSHOTS.md) | [![Image info](docs/screenshots/03-info.webp)](docs/SCREENSHOTS.md) |
| **Thumbnail browser**<br>Bottom filmstrip with on-demand previews | **Image info**<br>EXIF / GPS / histogram on `Tab` |
| [![Double-page spread](docs/screenshots/04-spread.webp)](docs/SCREENSHOTS.md) | [![Image effects](docs/screenshots/06-effects.webp)](docs/SCREENSHOTS.md) |
| **Double-page spread**<br>Photo books and comics side by side | **Image effects**<br>Invert / gamma / rotate / resampling |
| [![Context menu](docs/screenshots/07-context-menu.webp)](docs/SCREENSHOTS.md) | [![Settings](docs/screenshots/09-settings.webp)](docs/SCREENSHOTS.md) |
| **Context menu**<br>Grouped, with shortcuts | **Settings**<br>Consistent layout in light and dark themes |
| [![Viewer context menu settings](docs/screenshots/10-context-menu-settings.webp)](docs/SCREENSHOTS.md) | [![Start screen](docs/screenshots/11-start.webp)](docs/SCREENSHOTS.md) |
| **Viewer context menu**<br>Outline plus live preview | **Start screen**<br>Drop a file, pick one, open a folder |

**[All 11 screenshots (with captions) →](docs/SCREENSHOTS.md)**

## Features

**Viewing core**

- Zoom / pan / fit to window / actual size / full screen
- Rotate 90° / flip horizontally and vertically / interactive crop (drag a box, press Enter) / proportional resize
- Slideshow with configurable interval, set as wallpaper

**Browsing**

- Directory sequence navigation (arrow keys / Page Up-Down / Space)
- Bottom filmstrip with asynchronously decoded thumbnails
- Animated GIF and multi-page TIFF frame stepping (Ctrl+←/→)
- Favorites and recent files

**Formats** (Qt6 plugins plus optional libraries)

- Common: PNG / JPEG / BMP / GIF / WebP / TIFF / ICO and more
- RAW: DNG / NEF / CR2 / ARW / RW2 and more (libraw)
- Modern: HEIC / AVIF (libheif)

**Metadata**

- EXIF / GPS panel with a hand-written parser (no GPL dependency), one-click jump to a map
- Histogram

**File operations**

- Save as (PNG / JPEG / BMP / WebP / TIFF), batch format conversion, printing

**Product details**

- Dark and light themes, settings dialog, 9 UI languages (Simplified/Traditional Chinese, English, Japanese, Korean, French, German, Spanish, Russian), portable mode
- No telemetry, no promotion

**Explorer integration** (`shell-ext/`, bare Win32 COM + WIC, no Qt dependency)

- File Explorer thumbnails for files with embedded PSD / PSB previews, plus context-menu commands for browsing, conversion, preview, and image info

## Build

Prerequisites: CMake ≥ 3.16, Qt 6 (Widgets / Concurrent / PrintSupport / LinguistTools),
optionally libraw / libheif (pkg-config).

Main application:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/path/to/Qt
cmake --build build
```

Shell extension (Windows only, `shell-ext/`):

```bash
cmake -S shell-ext -B build-shell64 -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build-shell64
# run shell-ext/scripts/Register-SoleThumb.ps1 as administrator to register
```

32-bit cross-build, self-test and unregistration: see [shell-ext/README.md](shell-ext/README.md).

One-liner with MSYS2:

```bash
pacman -S --needed mingw-w64-x86_64-{toolchain,cmake,ninja,qt6-base,qt6-imageformats,qt6-tools,libraw,libheif}
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/mingw64
cmake --build build
```

## Layout

```
src/          application sources (21 modules, ~17.6k lines of C++)
shell-ext/    Explorer shell extension: thumbnail + context menu (COM)
shell/        earlier shell extension: thumbnail + preview pane (kept for reference)
translations/ .ts language files (9 languages)
resources/    icons and UI artwork, all drawn for this project (see docs/ATTRIBUTION.md)
config/       portable configuration (config.ini, not tracked)
docs/         screenshots, asset provenance, design guidelines
website/      official static website source (https://xdst2.github.io/soleview/)
packaging/    NSIS installer script
```

## Assets and licensing

All UI artwork (`resources/skin/`), the new application icon (`resources/soleview.ico`), and the legacy fallback icon (`resources/quikview.ico`) were drawn
for this project. No third-party image assets are included. Size, byte count and SHA-256 of every
file are recorded in `resources/skin/PROVENANCE.json`; the `source` field distinguishes files that
are generated by script from baked bitmaps. The generator and its parameters are documented in
[docs/ATTRIBUTION.md](docs/ATTRIBUTION.md).

Third-party libraries and trademark notices: see [NOTICE](NOTICE).

## Contributors

SoleView was designed, implemented, tested and documented jointly by the author and the following AI collaboration tools:

- **Agent platforms**: ChatGPT, WorkBuddy, Trae, Doubao, ZCode, OpenCode.
- **Models**: DeepSeek-V4.1 flash, GLM-5.3 flash, GLM 5.3, ChatGPT 6.1 solo, ChatGPT 6.2 solo.

## Disclaimer

- This project is an independent implementation. It is not affiliated with, authorized by, or
  endorsed by Honeyview or Bandisoft.
- It contains no Honeyview code, binaries, icons, skin assets or language files. UI dimensions,
  frame order and hit-box layout were implemented independently from publicly observable behavior.
- "Honeyview" and related trademarks belong to their respective owners.

## License

[MIT](LICENSE)
