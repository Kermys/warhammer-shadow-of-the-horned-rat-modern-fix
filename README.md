# Warhammer: Shadow of the Horned Rat — Modern Windows 10/11 Fix

> **Status:** `v1.0.2` — **Public Beta** (tested on Windows 11 4K / 240 Hz with the Steam release; full campaign playthrough still pending — see [CHANGELOG.md](CHANGELOG.md), and please open an issue with `EnableLog=1` if you run into any edge cases!)

A lightweight, drop-in 32-bit `dsound.dll` proxy that modernizes **Warhammer: Shadow of the Horned Rat** (1995) for modern Windows 10/11 high-resolution and high-refresh-rate monitors — with **zero modifications** to `WHSHR.exe` or `rtfix.dll` on disk.

---

## Included Fixes

| Fix | Problem Solved |
| :--- | :--- |
| **No Display Mode / Refresh Rate Reset** | Blocks `ChangeDisplaySettingsA(640x480)` so your monitor stays at its native resolution and refresh rate (e.g. 4K / 240 Hz) — no black-screen mode switching, no 60 Hz fallback, and no scrambled desktop icons. |
| **Flicker-Free 4:3 Borderless Fullscreen Upscaling** | Keeps the game's native 640×480 WinG/GDI main window and all 46 child windows (`Button`, `BitmapScrn`, `CommanderClass`, `MagicContClass`, `TextOutA`, Smacker videos) pixel-accurate in a persistent layered offscreen surface, then scales it cleanly to 4:3 fullscreen with black pillarboxes (or optional stretch). Only re-blits when a frame changes (`memcmp`), eliminating flicker completely. |
| **Full Mouse, Drag & Custom Cursor Mapping** | Maps pointer coordinates, `GetCursorPos`, `WM_SETCURSOR` (in-game Warhammer cursors), edge scrolling, and captured drags / Win32 `Button` clicks (`WH_GETMESSAGE`) accurately from monitor coordinates back into the 640×480 child window hierarchy. |
| **High-DPI Font Overflow Fix** | Hooks `GetDeviceCaps(LOGPIXELSX/Y)` to return `96 DPI`, preventing Windows 125%–200% DPI scaling from clipping or overflowing legacy GDI menu text. |
| **Borderless Alt-Tab Lock** | Intercepts `WM_ACTIVATE(WA_INACTIVE)`, `WM_STYLECHANGING`, and `SetWindowLongA` so the game never restores a classic title bar / window border or shrinks when you Alt-Tab out. |
| **Background Audio (Music & Battle SFX)** | Blocks `WM_ACTIVATEAPP(FALSE)` from triggering `MIDI_PauseTune` / battle pause, adds `DSBCAPS_GLOBALFOCUS` to all secondary DirectSound buffers, and downgrades `DSSCL_EXCLUSIVE` to `DSSCL_PRIORITY` so music and battle audio continue seamlessly in the background. |
| **100% Portable Folder / NAS Support** | Automatically enables Windows High-DPI awareness in-process (`SetProcessDpiAwarenessContext` — no Registry `AppCompatFlags` needed!) and sets the working directory to the game folder (`.\warhammer.ini` & `SAVE\`), so the entire game folder can be moved to a NAS, USB drive, or another PC and launched directly via `WHSHR.exe`. |
| **Clean Startup (Skip Disclaimer)** | Hides the unskippable startup legal disclaimer bitmap during engine initialization and trims its artificial 3-second wait to 1 ms while keeping the full intro video and narrative text intact. |
| **Optional Player Unit Boost (Off by Default)** | When enabled via `[Cheats] BoostPlayerUnits=1` in `whshr_fix.ini`, boosts all `PLAYER_SCRIPT` regiments on-the-fly (`WS=8, BS=8, S=7, T=9, W=9, A=3, Ld=10`) while preserving `M`, `I`, `s_mount`, and `s_armr` (so unit movement is never broken) — without modifying any `.MRC` files on disk. |
| **Clean Shutdown** | Avoids loader-lock and re-entrant window teardown crashes when exiting the game. |

---

## Installation

1. Download `dsound.dll` (and optionally `whshr_fix.ini`) from the [**Releases**](../../releases/latest) page.
2. Copy `dsound.dll` (and `whshr_fix.ini` if you want to customize settings) into your game directory next to `WHSHR.exe`, e.g.:
   ```text
   <SteamLibrary>\steamapps\common\Warhammer Shadow of the Horned Rat\dsound.dll
   ```
3. Launch `WHSHR.exe` directly (or via Steam). No manual Windows High-DPI compatibility flags or Registry entries are required — `PortableMode=1` handles High-DPI awareness and working-directory resolution automatically, even when running from a NAS share or copied folder.

To uninstall, simply delete `dsound.dll` (and `whshr_fix.ini` / `whshr_fix.log` if present) from the game folder.

---

## Configuration (`whshr_fix.ini`)

Configuration is **optional** — if `whshr_fix.ini` is not present, all fixes run with the recommended defaults below. Place `whshr_fix.ini` next to `dsound.dll` to toggle individual features:

| Section | Key | Default | Description |
| :--- | :--- | :---: | :--- |
| `[Display]` | `BorderlessUpscale` | `1` | `1` = keep native monitor resolution/Hz and upscale 640×480 to borderless fullscreen; `0` = disable display/scaling hooks. |
| `[Display]` | `KeepAspectRatio` | `1` | `1` = preserve 4:3 aspect ratio with black pillarboxes; `0` = stretch to fill the entire screen. |
| `[Display]` | `SharpScaling` | `1` | `1` = crisp nearest-neighbor pixel scaling (`COLORONCOLOR`); `0` = smooth bilinear scaling (`HALFTONE`). |
| `[Display]` | `FixHighDpiFonts` | `1` | `1` = return `96 DPI` for `GetDeviceCaps(LOGPIXELSX/Y)` to prevent GDI font overflow on High-DPI displays. |
| `[Window]` | `BlockAltTabBorder` | `1` | `1` = prevent `WHSHR.exe` from restoring window borders or shrinking on Alt-Tab. |
| `[Audio]` | `BackgroundAudio` | `1` | `1` = keep MIDI music and DirectSound SFX playing while Alt-Tabbed out. |
| `[Startup]` | `SkipDisclaimer` | `1` | `1` = hide the unskippable startup disclaimer bitmap & trim its 3-second wait (intro video and text stay intact). |
| `[Startup]` | `PortableMode` | `1` | `1` = auto-enable High-DPI awareness (no Registry flags needed) and set working directory to the game folder so it runs directly from a NAS or any moved folder. |
| `[Cheats]` | `BoostPlayerUnits` | `0` | `0` = vanilla balance (default); `1` = boost all `PLAYER_SCRIPT` units in memory when `.MRC` files load (`WS=8, BS=8, S=7, T=9, W=9, A=3, Ld=10`; leaves `M`, `I`, `s_mount`, `s_armr` and disk files untouched). |
| `[Debug]` | `EnableLog` | `0` | `1` = write `whshr_fix.log` next to `dsound.dll` for troubleshooting. |

Example `whshr_fix.ini`:

```ini
[Display]
BorderlessUpscale=1
KeepAspectRatio=1
SharpScaling=1
FixHighDpiFonts=1

[Window]
BlockAltTabBorder=1

[Audio]
BackgroundAudio=1

[Startup]
SkipDisclaimer=1
PortableMode=1

[Cheats]
BoostPlayerUnits=0

[Debug]
EnableLog=0
```

---

## How It Works

Unlike pure DirectDraw games, *Warhammer: Shadow of the Horned Rat* is a multi-child-window Win32 GDI + WinG (`WING32.dll`) application whose `WHSHR.exe` spawns dozens of `WS_CHILD` windows (`Button`, `BitmapScrn`, `CommanderClass`, `MagicContClass`, `LoadSaveClass`, etc.) positioned at exact 640×480 coordinates.

`dsound.dll` forwards all DirectSound exports (`@1`–`@12`) to the real `%SystemRoot%\SysWOW64\dsound.dll` while applying targeted IAT hooks on `WHSHR.exe` and `rtfix.dll`:

- Keeps the main `Glue` window borderless at `(0, 0, 640×480)` with `WS_EX_LAYERED` (`LWA_ALPHA = 255`) so Windows DWM maintains a persistent offscreen backing surface.
- Creates an owned `WS_EX_NOACTIVATE` borderless black presenter window covering the monitor, reads the 640×480 backing surface via `BitBlt` (only re-blitting on changed frames via `memcmp`), and scales it to the monitor via `StretchBlt`.
- Recursively maps pointer events (`ChildWindowFromPointEx`), `WM_SETCURSOR`, `GetCursorPos`, and captured drag/button messages (`WH_GETMESSAGE`) from monitor coordinates back into exact 640×480 child client coordinates.

---

## Building from Source

Requires a 32-bit x86 MinGW / `llvm-mingw` C++ toolchain (Linux cross-compile or MSYS2 on Windows):

```bash
make
# Output: build/dsound.dll
```

To specify a custom compiler path:

```bash
make CXX=/path/to/i686-w64-mingw32-clang++
```

---

## License & Legal / Rights Holder Notice

- **License:** This project's original source code is licensed under the [**MIT License**](LICENSE).
- **No Copyrighted Assets:** This repository contains **only** original C++ source code, configuration, and build scripts. No game executables, DLLs, scripts, audio, or graphical assets from *Warhammer: Shadow of the Horned Rat* are included or distributed. You must own a legitimate copy of the game (e.g. on Steam or GOG).
- **Non-Commercial Preservation & Takedown Policy:** This is an independent, non-commercial compatibility and preservation project. *Warhammer* is a trademark of Games Workshop Limited; this project is not affiliated with, endorsed by, or sponsored by Games Workshop, Mindscape, or Electronic Arts. **If any rights holder objects to this repository or wishes it to be taken down, please open an issue or contact the repository owner and it will be removed promptly.**
- **Transparency:** Reverse-engineering analysis and C++ proxy implementation were developed with AI-assisted tooling and verified live on Windows 11 (4K / 240 Hz).
