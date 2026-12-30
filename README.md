# Age of Empires: The Rise of Rome, cross-platform

A cross-platform implementation of *Age of Empires: The Rise of Rome* in C++. One codebase
builds the game for Linux, Windows, macOS and the web browser.

It is the game's own engine, not a remake: the source was
[decompiled from the original executable](https://github.com/dcostap/aoe1-decomp), then ported to SDL2, 64-bit
and WebAssembly. It reads the original data files, so you need your own copy of the game.

## Platforms

| Platform | Build | Status |
| --- | --- | --- |
| Web browser (WebAssembly) | `make web` | Playable, with multiplayer. The most actively developed port. |
| Linux, 64-bit | `make linux64` | Builds |
| Linux, 32-bit | `make linux` | Playable |
| Windows, 64-bit | `make win64` | Builds |
| Windows, 32-bit | `make clang` | Playable (tested under Wine) |
| macOS, Apple Silicon or Intel | `make macos` | Experimental: the build script exists, but no successful build is recorded yet |

"Builds" means it compiles and links, but no play test is recorded. There is also an experimental
64-bit WebAssembly build, `make web64`.

Limitations:

- Multiplayer works only in the 32-bit browser build, between players using the same build.
- The intro videos do not play in the browser or on Linux.
- The ports are in English only.

## What's new compared to the original

- Widescreen: 1280x720, 1600x900 and 1920x1080, with larger text
- Mouse-wheel zoom
- Rally points: select a building and right-click where its new units should go
- Press `.` to jump to the next idle villager
- Better unit pathfinding
- In the browser: multiplayer through a small [relay server](server/relay/README.md), and MIDI music

## Build and play

You need:

- **The game**: Age of Empires with the Rise of Rome expansion, installed. The browser build
  also accepts the Gold Edition disc as a folder or an `.iso` image.
- **Widescreen art**: `inter_up.drs` from the UPatch HD mod
  ([how to get it](#widescreen-art)). Optional: without it, the game uses its original
  graphics at 1024x768 or 800x600.
- **Python 3.12 or later**, `git`, `make` and `patch`

Run everything from the repository root. The Linux, Windows and browser builds are made on
Linux; the macOS build is made on a Mac. First, set up the Python environment:

```sh
python3 -m venv build/linux-venv
build/linux-venv/bin/pip install iced-x86 pefile capstone
```

The build scripts download the pinned SDL2 packages and fonts on first use. Each build goes to a
new folder, `build/<target>/<time>/`. `make help` lists all targets.

### Widescreen art

The menu backgrounds and control bars for the widescreen sizes come from
[UPatch HD](https://upatch-hd.weebly.com/download.html), a separate mod. This repository does not
include them, and the build scripts do not download them.

Without them, the desktop builds use the original graphics, at 1024x768 or 800x600. In the
browser, players choose HD or original graphics, and HD needs the file on the server.

1. Install UPatch HD over your copy of The Rise of Rome. Its installer needs the game to be
   installed already.
2. Find `inter_up.drs` (about 190 MB) in the game's `data2` folder.
3. For a desktop build, leave the file there, or copy it to the `data2` folder of the install you
   play from. For the browser build, link it to where the build looks for it:

   ```sh
   ln -s /path/to/game/data2/inter_up.drs build/third_party/inter_up.drs
   ```

### Browser

Follow the [web port guide](port/web/README.md). It covers installing Emscripten, building,
serving the page and setting up multiplayer.

### Linux

Install clang, lld, the C++ development files, SDL2 and SDL2_ttf, then run `make linux64`.
The 32-bit build, `make linux`, needs the 32-bit versions of the libraries
([details](workflow/docs/linux_build.md)).

Copy `empiresx` and the `fonts` folder from the build into the game's install folder, and run
it from there:

```sh
./empiresx NOSTARTUP GAMECD
```

### Windows

Both builds are cross-compiled on Linux with clang and lld:

- `make win64` also needs MinGW-w64.
- `make clang` also needs the headers and libraries from Visual C++ 6.0
  ([details](workflow/docs/clang_build.md)).

Copy `empiresx.exe`, `SDL2.dll`, `SDL2_ttf.dll` and the `fonts` folder into the game's install
folder. Keep a copy of the retail `empiresx.exe` if you want it back. Then run:

```bat
empiresx.exe
```

Add `WINDOW` to start in a window. Alt+Enter switches between window and full screen.

### macOS

```sh
brew install sdl2 sdl2_ttf
make macos
```

Then copy and run it as on Linux. This build is untested, so reports are welcome.

## How the code is organized

| Folder | Contents |
| --- | --- |
| `src/`, `include/` | The game, shared by every platform |
| `port/sdl/` | Window, input, graphics, text and sound on SDL2 |
| `port/asm/` | C++ versions of the original's hand-written assembly |
| `port/linux/` | Replacements for the Win32 and Microsoft C runtime calls, also used on macOS and the web |
| `port/win64/`, `port/web/` | Code for one platform |
| `port/net/`, `server/relay/` | Multiplayer client layer and relay server |
| `workflow/` | Decompilation notes, guides and [porting documents](workflow/docs/) |

## License

The repository is released under [CC0 1.0](LICENSE). The game's data files are not included.
This is an unofficial project, not affiliated with or endorsed by Microsoft.
