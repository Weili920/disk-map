# Disk Map — plan

See what fills a drive: every folder and file is a block sized by the space it takes, colored by
its kind, nested inside its folder. Find the big things, open them in Explorer, and read a
folder again after cleaning it up.

## v0.1 (2026-12-15)

### Start
- The home screen lists the drives as they are found, local ones first, then network drives: each card has the drive's label (or its kind: Local disk, Removable disk, Network drive, CD/DVD drive, RAM disk) and letter, a bar of the used space (red when less than 10% is free) and "N free of M". Click one to map it.
- **Choose a folder…** opens the folder picker.
- **Drop** a folder on the window to map it; a dropped file maps the folder it is in.
- **Command line**: `disk-map.exe <folder>` maps it at once. `C:` means the drive's root; a quote at the end (what `"C:\"` turns into) is ignored; arguments starting with `/` are ignored.
- With a map open, the home screen (⌂ at the top left) also has **Back to the map**.
- A folder that can't be opened says why above the cards.

### Scanning
- Folders are read in parallel, 8 at a time on an SSD, 2 on a hard disk (it would only seek more), 4 on a network drive or when the disk's kind is unknown. Each folder is read in one call per 64 KB of entries (`GetFileInformationByHandleEx`), which gives sizes and attributes without opening any file.
- While reading: the folder being read, the files, folders and space found so far, and the time. Mapping a whole drive shows a progress bar against the drive's used space; a folder shows a moving bar.
- **Stop** shows what was read so far. Folders not read yet are marked (their tooltip says so), and the status bar says it stopped early.
- Not followed: junctions, symbolic links and mount points (so nothing is counted twice, and `C:\Users\All Users` isn't a second `ProgramData`). Cloud folders (OneDrive) are read; files only online take nothing on disk.
- Hard links are counted once for each name they have (a known limitation: WinSxS looks bigger than it is).
- **Folders that can't be read** (access denied) count as empty. The status bar says how many, with **Run as administrator**, which starts the app again elevated on the same folder (Windows asks first) and closes this window. Running elevated, the link isn't shown.
- **Read again**: F5 or ⟳ reads the whole thing again. Right-click › **Read this folder again** reads only that folder (a file: the folder it is in; a gap between blocks: the folder shown), after deleting things, say, and updates every total above it; the map stays where it was.
- One scan at a time: while reading, the home button is hidden.

### The map
- A squarified treemap: each block's area is its share of the folder shown, blocks are about square, and the biggest come first (top left). A folder is a frame with what's in it inside; one at least 40×34 px gets a title strip with its name and size. Files take their category's color.
- Blocks too small to see (under about 6 square pixels) aren't drawn: each folder's are summed into one hatched block, "N small items". At most 25,000 blocks are drawn; past that, folders deep down are drawn as plain gray blocks ("Too many items to draw here: zoom in to see them"). Making the window much bigger asks for the finer detail.
- **On disk / File size** (top bar, saved): On disk is the space files take, cluster by cluster, which is what deleting them frees (compressed, sparse and online-only files take less); File size is their length.
- Names and sizes are written on blocks big enough for them.
- **Point** at a block: it is outlined, a tooltip gives its name, size and share of the view (a folder: its file count; a file: its extension and category), and the status bar its full path.
- **Click** a block to select it. **Double-click** opens it in Explorer: a folder opens; for a file, its folder opens with the file selected; small items open their folder.
- **Zoom in**: click a folder's title strip, scroll up over a block (into the folder under the pointer, one level), Enter on a selected folder, double-click a folder in the side panel, right-click › Zoom in.
- **Zoom out**: Backspace, Alt+Left, the mouse's back button, scroll down, right-click › Up one level, or a folder in the breadcrumbs at the top (each part of the path, from the scanned folder down).
- **Right-click** a block: Open folder (a file: Show in folder), Zoom in, Read this folder again, Copy path, Properties (Windows' properties dialog), Up one level. Between blocks: Read this folder again, Up one level. Ctrl+C copies the selected item's path.
- Esc closes the menu, or clears the selection.

### Colors
- Eight kinds of file, each with a fixed color, and gray for the rest (light / dark theme):
  - Documents (pdf, Office, text, ebooks…): blue `#257de0` / `#338ced`
  - Programs (exe, dll, sys, msi, apk…): orange `#f47230` / `#e76624`
  - Code (sources, scripts, web, config, object files…): aqua `#00b894` / `#00a888`
  - Archives & disk images (zip, 7z, iso, vhdx, wim…): yellow `#f2a600` / `#d28e05`
  - Images (jpg, png, raw, psd, svg…): magenta `#ee7fac` / `#e24d8b`
  - Audio (mp3, flac, wav…): green `#008a17` / `#0aac23`
  - Video (mp4, mkv, mov…): violet `#6a4ce2` / `#9887ef`
  - Game data (pak, vpk, uasset, bundle, bsa…): red `#ec4647` / `#eb6263`
  - Other: gray `#a3a9b3` / `#6b717c`
- The full lists are `CAT_EXTS` in `src/ui.html`. The colors are a validated categorical palette, in its order.
- A file's extension is what follows its last dot, in lower case. Not an extension: a leading dot (`.gitignore`), a trailing one, more than 12 characters, or a space after the dot.
- Folders are dark frames; folders not drawn inside are gray blocks.

### Side panel
- The panel button (top right) shows or hides it (saved), with two tabs (the last one used is saved):
- **Contents**: the folder shown, its size and files, and its share of the whole scan; for a drive's root, the drive's used, total and free space. Then what's in it, biggest first (up to 400 rows), each with its size and a bar of its share. Pointing at a row outlines it in the map; a click selects it, a double-click zooms into a folder or opens a file's folder, right-click opens the menu.
- **File types**: the categories with their share of the view, then the extensions, biggest first (the top 80, the rest as "All other types"), with how many files and how much space. Pointing at an extension dims the whole map except that extension's files.

### Status bar
- Left: the item pointed at or selected (its path, size and share of the view), else the folder shown.
- Right: "Stopped early" when folders weren't read, the unreadable folders with Run as administrator, then the scan's files, size and how long it took.

### Settings (⚙ at the top right)
- Theme: Use system setting (default), Dark, Light. Language: Use system setting (default), English, 繁體中文. Both apply at once.
- A short list of the mouse and keys, and the version.

### Language
- English or Traditional Chinese (繁體中文): everything the app says, the page's words and the app's own (the folder picker, errors). A change applies at once.
- Use system setting takes the top of Windows' preferred languages (Settings › Time & language › Language & region), not the display language: Traditional Chinese for zh-Hant, zh-TW, zh-HK, zh-MO; English for anything else, Simplified Chinese too. Without that list, the display language.
- The setting is also kept in `window.bin`, so the window title is right before the page loads.

### App shell
- Browser behavior is off: no browser shortcuts, DevTools, page or pinch zoom, swipe navigation, autofill, or the browser's right-click menu. Nothing may navigate away from the page once loaded.
- If the page's process dies, the page loads again with the map it had (the tree lives in the app), or the scan going on.
- The first launch opens the window centered at 1180×760 (shrunk to fit the screen); later launches where it was closed (maximized too). Minimum 640×420. The title bar follows the theme.
- Nothing goes online.
- Data in `%LOCALAPPDATA%\DiskMap`: `settings.json` (the page's settings), `window.bin` (window place, the title bar's colors and the language setting) and WebView2's folder `EBWebView\`. Nothing is written next to the exe.

### Messages between the page and the app
- The page sends strings: a verb, then its fields on separate lines. Those with an answer carry a request number, and the answer is JSON `{ re: <number>, ... }`.
  - `ready`; `state\n<settings json>`; `drives`; `pick\n<req>` → `{path}` or `{cancelled}`; `scan\n<path>`; `rescan\n<dir id>`; `stop`.
  - `view\n<req>\n<dir id>\n<alloc|size>\n<min area px²>\n<area px²>\n<max nodes>` → `{path, trail: [{n, d}], denied, pending, root}`, or `{busy}` / `{missing}`. `root` is the folder's tree, pruned: a folder `{n, s, d, f, x?, c?}` (`d` its id, `f` its files, `x` 1 = unreadable, 2 = not read; `c` only when opened), a file `{n, s}`, small items `{n: '', s, k}` (`k` how many). Items under `size × min area / area` bytes go into small items; past max nodes, the smallest folders stay closed. The view's own name is `''`.
  - `types\n<req>\n<dir id>\n<alloc|size>` → `{types: [{e, s, c}]}` (extension, bytes, files; `e: '*'` sums the rest).
  - `open`, `copy-path`, `properties`: each `\n<dir id>\n<file name, or '' for the folder>`.
  - `elevate\n<path>`; `title\n<text>`; `lang\n<auto|en|zh-TW>`; `theme\n<dark|light>\n#rrggbb`; `drop` (with the dropped File objects).
- From the app: `{type: 'init', version, winLang, state, path, admin, again}` (`winLang`: `en` or `zh-TW`; `path`: a folder from the command line; `again`: after the page's process died, the last `scanned` or a `scanning`), `{type: 'drives', done, drives: [{root, label, type, fs, total, free}]}` (sent again as each drive is found), `{type: 'scanning', dir, path, used}`, `{type: 'progress', files, dirs, alloc, ms, current}` (every 200 ms), `{type: 'scanned', dir, path, root, ms, stopped, size, alloc, files, dirs, denied, pending, volTotal, volFree}`, `{type: 'scan-error', path, error}`.
- Folder ids: a folder read again keeps its id; those under it get new ones.
