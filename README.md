中文版：[README.zh-CN.md](README.zh-CN.md)

# MdReader

A lightweight native Markdown reader and editor for Windows. A single ~`1.9 MiB` static executable built on Win32, Direct2D, DirectWrite, and md4c, with a cold start of about 30 ms, no runtime libraries needed — unzip and run.

![MdReader light-mode reading screenshot](docs/screenshot.png)

## Interface in Action

> A minimal black-white-gray hierarchy with no distracting extra buttons: by default only 4 pure-icon buttons in the top bar (Preview/Source, light/dark theme, font zoom `Aa`, outline panel); all auxiliary controls appear only when needed.

| Light mode · borderless inline editing + outline | Source mode · monospace auto-wrap + line numbers + outline sync |
| :---: | :---: |
| ![Inline editing and outline](docs/outline.png) | ![Source mode (monospace + auto-wrap)](docs/source.png) |

![MdReader dark mode, C# syntax highlighting, and outline panel](docs/dark.png)

## Built-in Selection Translation (Youdao Dictionary + Auto Pronunciation)

A built-in, standalone, lightweight translation module, compiled into the single-file `MdReader.exe` with no additional external dependencies, so you can look up words while reading English technical articles without switching away from the screen:

- **Zero-interference triggering**: only triggered by **`Alt + text selection`**, **`Alt + double-click a word`**, or pressing **`Ctrl+Shift+T`** after selecting — never interfering with everyday text selection, copying, or inline editing; Preview and Source modes behave identically.
- **Pronunciation plays as soon as the lookup pops up**: words automatically show US/UK phonetics, low-saturation part-of-speech accent colors, and concise Chinese definitions, **with US pronunciation auto-played when the card pops up**; click the US/UK phonetic capsule to replay anytime; a built-in 64-entry in-memory cache makes repeat lookups instant.
- **Automatic routing for words vs. long sentences**: words show a dictionary detail card; selecting multiple words or a complete sentence automatically switches to a minimal translation card.
- **One-click toggle in the status bar**: takes up none of the 4 top-bar icon slots — it lives in the `● 译` capsule on the right of the status bar; click to toggle the plugin on/off, and the state is persisted.
- **Look and go**: press `Esc`, click outside the card, scroll the page, or keep typing to dismiss it automatically; network requests reuse the system proxy bridge, with loading skeleton states and one-click retry on timeout.

| Dark mode · word lookup with auto pronunciation (live screenshot) | Light mode · sentence translation and lightweight plugin toggle in the status bar (live screenshot) |
| :---: | :---: |
| ![Word lookup card, live screenshot](docs/translate-word.png) | ![Sentence translation card and plugin toggle, live screenshot](docs/translate-sentence.png) |

## Core Features

- **Clean when reading, smooth when editing**: drag a file in to read; Preview mode supports multi-line selection across paragraphs — click into any paragraph for borderless inline editing, with IME pinyin shown inline at the cursor in real time for Chinese input; press `Esc` or click elsewhere to restore the layout.
- **One editing experience across two modes**: press `Ctrl+E` to switch seamlessly between Preview and Source modes, sharing the same undo/redo stack and selection position; supports drag-to-reorder single-row multi-tabs and an overflow menu.
- **Complete everyday Markdown**: supports headings, lists, task checkboxes, blockquotes, tables (extra-wide tables get an automatic horizontal scrollbar), LaTeX inline/block formula rendering, native Mermaid diagram rendering, color syntax highlighting for code blocks, in-page anchors, and relative link navigation (inline editing and Source mode support `Ctrl + Click` to follow links).
- **Local and remote image support**: supports async loading of remote images via WinHTTP + system proxy bridge, and WIC in-memory decoding (including WebP); pasted, dragged, or selected local images are automatically archived into a sibling `<document name>.assets/` folder (unsaved drafts are staged temporarily and moved automatically on save).
- **Hot reload on external changes, plus reading memory**: when a file's contents are modified externally or it is renamed, the view refreshes automatically within about 1 second while keeping your reading position; saving in place doesn't move desktop icons, and the app automatically remembers the last opened document, scroll anchor, theme, and plugin toggle state.

## UI Design Spec (Figma)

MdReader's interface and its built-in selection-translation components were designed in Figma under a unified minimal black-white-gray system and a 4px/8px grid, then reproduced pixel-for-pixel natively with Direct2D/DirectWrite:

| Minimal black-white-gray design system and top-bar spec | Selection-translation component states and low-saturation part-of-speech palette |
| :---: | :---: |
| ![MdReader design spec](docs/figma-design-system.png) | ![Translation component states and spec](docs/figma-translate-spec.png) |

## Download & Use

Go to [GitHub Releases](https://github.com/cjbbt001/mdReader/releases) to download the archive, unzip it, and run `MdReader.exe` directly.

Common command-line arguments:

```powershell
MdReader.exe path\to\file.md     # Open a specific file directly
MdReader.exe --dark / --light    # Specify dark or light theme
MdReader.exe --register          # Register as an optional opener for .md (--unregister removes it)
```

## Shortcuts

| Shortcut | Function | Shortcut | Function |
| --- | --- | --- | --- |
| `Ctrl+N` | New tab | `Ctrl+Tab` | Switch tabs |
| `Ctrl+O` / `Ctrl+S` | Open / Save | `Ctrl+E` | Preview / Source toggle |
| `Ctrl+J` | Toggle outline | `Ctrl+F` | Find in page (`F3` / `Shift+F3` to jump) |
| `Ctrl+B` / `Ctrl+I` | Bold / Italic | `Ctrl+K` | Insert link |
| `Ctrl+Wheel` / `Ctrl++` / `Ctrl+-` | Zoom text (70%–200%, saved across sessions) | `Ctrl+0` | Reset to 100% |
| `Ctrl+Z` / `Ctrl+Y` | Undo / Redo | `Esc` | Close translation popup / exit inline editing or find |
| `Alt + select / double-click` | Open selection translation with auto pronunciation | `Ctrl+Shift+T` | Translate current selection (or word at cursor) |

## Build from Source

Using MinGW-w64 (or the portable `w64devkit`):

```sh
sh build.sh
```

Or using Visual Studio 2022 + CMake:

```powershell
cmake -S . -B build/msvc -G "Visual Studio 17 2022" -A x64
cmake --build build/msvc --config Release
```

Note: network requests are only made on demand — when a document contains remote images or when selection translation is actively triggered. Markdown parsing is based on [md4c](https://github.com/mity/md4c) (MIT license); selection translation and pronunciation use the free Youdao Dictionary API.
