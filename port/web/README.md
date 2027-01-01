# Web port

The game in a web browser, compiled to WebAssembly with Emscripten. Each
player supplies their own copy of the game; the server adds only the wide-screen
art.

These steps are for Linux. Run the commands from the repository root.

## You need

- Python 3.12 or later, `git`, `make` and `patch`
- Emscripten (installed below)
- Age of Empires and Rise of Rome: an installed copy, or the Gold Edition disc
  as a folder or an `.iso` image
- Go 1.26 or later, only for multiplayer

You do not need the Visual C++ toolchain, or anything in `orig/` or `runtime/`.

## Set up once

Python packages:

```sh
python3 -m venv build/linux-venv
build/linux-venv/bin/pip install iced-x86 pefile capstone
```

Emscripten, at the version pinned in [`config/web.json`](../../config/web.json):

```sh
git clone https://github.com/emscripten-core/emsdk build/third_party/emsdk
build/third_party/emsdk/emsdk install 6.0.13
build/third_party/emsdk/emsdk activate 6.0.13
```

To use an emsdk you already have, set `EMSDK` to its folder instead. The build
does not check its version.

## Build

```sh
make web
```

The first build also downloads the other packages it needs. Each build goes to
a new folder, `build/web/<time>/`, and the last line printed is the path of its
`index.html`.

For a slower build with run-time checks, run
`build/linux-venv/bin/python tools/build_web.py --debug`. `--help` lists the
other options.

## Start

Browsers will not run the page from a `file://` address, so serve the newest
build locally:

```sh
python3 -m http.server 8000 --bind 127.0.0.1 -d "$(ls -d build/web/2*/ | tail -1)"
```

Open <http://localhost:8000/>. On the first visit, choose the game's folder
(the one with `data2`, `sound` and `language.dll`) or the disc. The browser
keeps a copy, along with settings and saved games, so later visits go straight
to the game.

That storage belongs to the exact address. Another port, or `127.0.0.1` instead
of `localhost`, starts empty. To choose the game files again, clear the site's
data in the browser; this also deletes the saved games.

### Graphics

With the game's files, the player also chooses the graphics:

- **HD** (the default): wide-screen sizes, 1280x720 to 1920x1080, with the art
  below.
- **Original**: only the pictures in the player's own copy, at 1024x768 or
  800x600. Nothing more is downloaded.

The browser keeps the choice. To change it later, open the page with `?art=hd`
or `?art=original`; that applies to the one visit.

### Wide-screen art

For HD, the server provides the wide-screen backgrounds and control bars, whatever copy
of the game the player chooses. They are in UPatch HD's `inter_up.drs` (190 MB).
Put the file, or a link to it, where the build looks for it:

```sh
ln -s /path/to/inter_up.drs build/third_party/inter_up.drs
```

Each build then places it beside `index.html`; `--hd-art` names another path.
Without it the build prints a warning, and the page stops with an error when HD
is chosen. When
you publish a build, upload `inter_up.drs` with it. Browsers download it once
and keep it.

### Skip choosing the game (testing only)

The page can take the game from a folder on its own server. Make the folder from
an installed copy:

```sh
python3 tools/make_web_test_data.py /path/to/installed/game
```

It prints the folder, with a random name such as `test-3f9c…`, and the address
to use. Put the folder beside `index.html` and open `/?devdata=test-3f9c…`. The
browser then keeps the game as usual, so later visits do not need the parameter.
The parameter does nothing if the browser already has a game.

The folder holds the retail game, and its name is all that protects it. Anyone
with the address can download the files, so do not share it, turn off directory
listings on the server, and delete the folder when you finish testing.

## Multiplayer

Players meet through a relay server. In a second terminal:

```sh
cd server/relay
go run . -addr 127.0.0.1:8765 -origins 'localhost:*'
```

The page reads the list of relays from `config.json` beside `index.html` when
it opens. A new build uses the public relay,
`wss://au.relay.playaoe.com:47624/relay`. For the local relay above, change the
file in the build's folder to:

```json
{
  "relays": [
    { "name": "Local", "address": "ws://127.0.0.1:8765/relay" }
  ]
}
```

Then open <http://localhost:8000/>. No rebuild is needed. An address is a full
one, or a path on the page's own host, such as `/relay`. A page served over
HTTPS needs `wss://` addresses.

The list can hold up to 16 relays. The game's Multiplayer screen shows each by
its name, where the player picks one. With more than one, the page measures the
time to each while it loads and puts the fastest first, which the game
preselects. Relays that do not answer come last. Players on different relays
cannot see each other's games, so friends must pick the same one. Files with a
single `"relay": "ADDRESS"` still work; the game shows it as "Internet".

A new build starts from [`config.json`](config.json) in this folder. To use
another address for one build, pass `--relay ADDRESS` to `tools/build_web.py`.
For a quick test, `?relay=ADDRESS` in the page's address overrides the file.

Players see only games hosted from the same build. To try it alone, open the
address in two tabs. The [relay's README](../../server/relay/README.md) covers
running it for other people.

## Game statistics

With a `"stats"` address in `config.json`, the page reports each
game's start, end, length and whether it was multiplayer to that server, which
also records the IP address and browser. A new
build uses the Australian relay; remove the line to send nothing. The
[relay's README](../../server/relay/README.md#game-statistics) has the details.

## Problems

| Symptom | Cause |
| --- | --- |
| `ModuleNotFoundError` | The Python packages are missing, or `make` uses another Python. Pass one with `make web PYTHON=/path/to/python`. |
| `emcc not found: install emsdk` | Emscripten is not in `build/third_party/emsdk`, and `EMSDK` does not point to it. |
| A source fails to compile, or the link fails | See `report.json` and `link.log` in the build's folder. |
| The page does not show a new build | The server still serves the old folder. Restart it. |
| No multiplayer games are listed, or the connection fails | The relay is not running, `config.json` names the wrong address, or the page was opened at `127.0.0.1`, which `-origins 'localhost:*'` does not allow. The browser's console has the details. |

## More

- [Design, progress and known gaps](../../workflow/docs/emscripten_port.md)
- `make web64` builds for 64-bit WebAssembly, without multiplayer
