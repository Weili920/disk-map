# disk-map

See what fills a drive. Every folder and file is a block sized by the space it takes, colored by
its kind and nested inside its folder, so the big things stand out at a glance. The interface is
in English or Traditional Chinese: it follows the top of your Windows preferred languages, or the
one you pick in Settings.

- **One exe, nothing installed.** About 360 KB, using the WebView2 that ships with Windows 11.
- **Fast.** Folders are read in parallel straight from the file system's directory entries: a
  system drive with 600,000 files maps in about 20 seconds on an SSD.
- **Counts what deleting frees.** Sizes are the space files take on disk by default (or their
  length, at the flip of a switch). Junctions and symbolic links aren't followed, so nothing is
  counted twice.
- **Colored by kind.** Documents, programs, code, archives, images, audio, video and game data each
  have a color; a side panel totals the space by file type, and pointing at one shows where those
  files are.
- **Straight to Explorer.** Double-click a block to open its folder (a file's folder opens with the
  file selected). Zoom into any folder, and read just that folder again after cleaning it up.
- **Nothing goes online, nothing is changed.** It only reads; deleting is up to you, in Explorer.

## Use

1. Download `disk-map.exe` from [Releases](../../releases) and put it where it will stay, such as
   `%LOCALAPPDATA%\Programs\DiskMap\`.
2. Run it and pick a drive or a folder, or drop a folder on the window. `disk-map.exe <folder>`
   maps a folder at once.

Windows SmartScreen may warn about an unknown publisher the first time, because the exe isn't
signed. Click "More info", then "Run anyway".

Some folders (other users', parts of Windows) can only be read as administrator: the status bar
says how many were skipped, with a link to run the app again elevated. [docs/PLAN.md](docs/PLAN.md)
describes every feature, mouse action and key.

To uninstall, delete the exe and the `%LOCALAPPDATA%\DiskMap` folder (settings and window place).

**Requirements:** Windows 10 or 11 (x64) with the
[Microsoft Edge WebView2 Runtime](https://developer.microsoft.com/microsoft-edge/webview2/).
Windows 11 already has it.

## Build

You need Visual Studio 2022 or later, or just the Build Tools, with the
**Desktop development with C++** workload. Then run:

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
```

The script downloads the WebView2 SDK from nuget.org into `third_party\` the first time, then
builds `out\disk-map.exe`. The whole interface, treemap included, is [`src/ui.html`](src/ui.html),
embedded in the exe; [`src/main.cpp`](src/main.cpp) is the window around it, and the scanner and
its tree are in [`src/scan.h`](src/scan.h).

Tests: `node tests/core.test.js` (layout, formatting, file types) and
`powershell -ExecutionPolicy Bypass -File build.ps1 -Test` (the scanner, on a real temporary
folder). GitHub runs both on every push.
