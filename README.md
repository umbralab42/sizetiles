# SizeTiles

[Українською](README.uk.md)

Shows what is taking up space on a Windows drive. One small native exe (under 300 KB), no installer, no dependencies.

**[Website](https://umbralab42.github.io/sizetiles/)** | **[Download](https://github.com/umbralab42/sizetiles/releases)**

![Main window](docs/img/screenshot.png)

## Features
- Treemap: block size is space on disk, color is file type.
- Folder tree linked to the map, with smooth zooming.
- Search by name, highlight by file type.
- Open, show in Explorer, copy path, move to the Recycle Bin.
- Dark and light themes, high-DPI displays.

## Speed
On NTFS drives the program reads the Master File Table directly. This normally requires administrator rights. Without them, or on other file systems, it lists folders with several threads.

## Security and privacy
- The program never connects to the internet and collects nothing. It refuses network drives and `\\server` paths.
- It only deletes to the Recycle Bin, and only after you confirm. The Windows folder is protected.
- It creates no settings files or registry entries.

## Requirements
Any version of Windows 10 or 11. Tested on Windows 11; please open an issue if something is wrong on Windows 10.

| File | For |
|---|---|
| `SizeTiles.exe` | 64-bit Windows, which is almost everyone |
| `SizeTiles-x86.exe` | 32-bit Windows 10 and Windows on ARM. May run out of memory on drives with millions of files |

## Languages
Follows the Windows display language: English, Ukrainian, German, French, Spanish, Italian, Portuguese, Polish, Turkish, Japanese, Chinese. Anything else falls back to English. To pick one: `SizeTiles.exe --lang=de`. Translations are in [src/lang.h](src/lang.h); corrections are welcome.

## Controls
| Action | How |
|---|---|
| Zoom in | double-click or mouse wheel |
| Go up | Backspace, Esc or the mouse back button |
| Search | Ctrl+F |
| Rescan | F5 |
| Recycle | Del |

## Building
Requires Visual Studio Build Tools 2022 (C++), CMake and Ninja.

```powershell
.\build.ps1
```

The script builds both versions, runs the tests and puts the exe files in the project folder.

## Code signing policy
Releases are not signed yet. Roles, build origin and privacy policy: [CODE_SIGNING.md](CODE_SIGNING.md).

## License
[MIT](LICENSE)
