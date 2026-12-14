# LiteWallpapers

A tiny, dependency-free live wallpaper app for Windows 10/11. Pick a video, and it plays behind your desktop icons.

- Single ~150 KB `.exe` (native C++, Win32 + Media Foundation, GPU-accelerated decoding)
- Runs from the system tray
- Settings: scaling (fill / fit / stretch), all monitors, mute + volume, start with Windows
- Power saving: pause on battery, on Battery Saver, when a game / fullscreen app runs, when a window covers the desktop, and when the PC is locked

## Download

Grab `LiteWallpapers.exe` from the [latest release](../../releases/latest). No installation needed.

Best supported format: **MP4 (H.264)**. Other formats depend on the codecs installed in Windows.

## Build

GitHub Actions builds it on every push to `main` (see `.github/workflows/build.yml`).
Locally: open a *x64 Native Tools Command Prompt* and run the steps from the workflow inside `winapp/`.
