# Changelog

All notable changes to **Warhammer: Shadow of the Horned Rat — Modern Windows 10/11 Fix** are documented in this file.

## [v1.0.2] (Public Beta) — 2026-12-26

### Added
- **100% Portable / NAS Support (`[Startup] PortableMode=1`):** Automatically enables Windows High-DPI awareness in-process (`SetProcessDpiAwarenessContext` / `SetProcessDPIAware`) and sets the working directory to the game folder (`.\warhammer.ini` & `SAVE\`), eliminating any need for manual Registry `AppCompatFlags` and allowing direct launch from a NAS share, USB drive, or copied folder.
- **Optional Player Unit Boost (`[Cheats] BoostPlayerUnits=0`):** Off by default; when enabled in `whshr_fix.ini`, boosts all `PLAYER_SCRIPT` regiments on-the-fly (`WS=8, BS=8, S=7, T=9, W=9, A=3, Ld=10`, leaving `M`, `I`, `s_mount`, and `s_armr` untouched) via read-only `.MRC` redirection without modifying any original game files on disk.

### Fixed
- **Menu clicks unresponsive in `v1.0.1`:** Routed mouse button clicks through a custom asynchronous `WM_APP + 0x42` ring buffer (outside `0x200..0x209`) so `rtfix.dll`'s `PeekMessageA` mouse-queue flush never discards clicks, while preventing synchronous `SendMessageA` re-entrancy crashes during briefing/screen transitions.
- **Battlefield right-side click scrolling right:** Hooked `GetCursorPos`, `SetCursorPos`, `GetMessagePos`, `WindowFromPoint`, and `GetSystemMetrics` across `GAMEF.DLL`, `MINDM.DLL`, `SMACKW32.DLL`, `RLDDF.DLL`, and `RLDDI.DLL` (not only `WHSHR.exe`) and mapped `MSG.pt` in `WH_GETMESSAGE`.
- **Re-entrancy protection in frame presentation:** Added a re-entrancy guard (`s_inPresent`) to `PresentFrame` during rapid screen transitions.

## [v1.0.0] (Public Beta) — 2026-12-07

### Added
- Initial drop-in 32-bit `dsound.dll` proxy with zero modifications to `WHSHR.exe` or `rtfix.dll`.
- Blocks `ChangeDisplaySettingsA(640x480)` to preserve native monitor resolution and refresh rate (e.g. 4K / 240 Hz).
- Flicker-free 4:3 borderless fullscreen upscaling via `WS_EX_LAYERED` offscreen `BitBlt` + `StretchBlt` with frame-diff (`memcmp`) and black pillarboxes (or optional stretch).
- High-DPI font overflow fix (`GetDeviceCaps(LOGPIXELSX/Y)` returning `96 DPI`).
- Permanent borderless Alt-Tab lock (`WM_ACTIVATE(WA_INACTIVE)`, `WM_STYLECHANGING`, `SetWindowLongA`).
- Background MIDI music and DirectSound battle SFX (`WM_ACTIVATEAPP(FALSE)` block, `DSBCAPS_GLOBALFOCUS`, `DSSCL_PRIORITY`).
- Skips the unskippable startup disclaimer bitmap while keeping the full intro video and narrative text intact.
- Clean shutdown without loader-lock or re-entrant window destruction crashes.
- Optional `whshr_fix.ini` to toggle every feature individually.
