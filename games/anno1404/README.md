# Anno 1404 (GOG 2.01 v3)

Two games on this kit: `games/anno1404` is `Anno4.exe` and
`games/anno1404-venice` is the Venice expansion, `Addon.exe`. Each builds its own
app. Only your installed copy of the game is needed from outside this repository.

## Prerequisites

- macOS on Apple silicon, with Xcode command-line tools.
- Python 3.13 or 3.14 (`brew install python@3.13`). The pinned packages have no 3.15 builds.
- `brew install innoextract` to unpack the GOG offline installer.
- The GOG installation, version 2.01 v3. `tools/setup.py` checks its hash.
- Ghidra is not needed. Each profile's `functions/` holds a function table for
  every file it translates (addresses only), and `tools/recomp/listings.py`
  turns it and your own copy into the listings the translator reads, in
  seconds. Ghidra 12.2 with a JDK (`brew install ghidra`) is only for `--ghidra`
  or a profile without tables.

## Build

### Convert your GOG copy into native Mac apps

From the kit root, the converter prepares, statically recompiles and packages
both the base game and Venice. It accepts either an extracted supported GOG
installation (`--install`) or its offline installer (`--installer`). The latter
needs `brew install innoextract`; keep the installer's `.bin` files beside its
`.exe`. Windows and CrossOver are not needed for extraction or conversion.

```sh
python3.13 -m venv .venv
.venv/bin/python -m pip install -r requirements-dev.txt
.venv/bin/python games/anno1404/tools/convert_gog.py \
    --installer "/path/to/setup_anno_1404_2.01_gog_v3_(82734).exe" \
    --work-dir "$HOME/Documents/Anno1404-conversion" \
    --game both
```

Add `--plan` to print the workflow without extracting or building anything.
Use `--game base` or `--game venice` to build one game. `--out /path/to/releases`
selects another release directory; otherwise archives are in `<work-dir>/releases`.
Executable and auxiliary DLL hashes must match the supported GOG 2.01 v3
profiles. History Edition and other releases are rejected.

The source checkout stays separate from generated files:

- `<work-dir>/installation`: extracted original data. Keep this while using
  the resulting apps; the game assets are read from this directory at runtime.
- `<work-dir>/games/<id>`: copied source profile and its private `original` link,
  listings in `analysis/`, generated translation/CMake outputs in `build/`.
  Existing customized profile files are preserved rather than overwritten.
- `<work-dir>/releases`: signed app archives and their license/player notices.
  These archives do not include the original game data. A moved app can ask for
  the extracted installation on first launch.
- `<work-dir>/conversion.json`: the source revision, games and original-data path.

Keep your own source changes, `game.toml`, `globals.toml`, runtime/translator
sources, authored analysis notes, original GOG inputs, and player profiles/saves.
Compiler output and generated listings can be regenerated. A `build/`
directory can also contain `profiles/` with saves: preserve those before any
future cleanup. The converter never removes existing builds or saves.

This command automates the existing recompiler; it does not establish additional
gameplay compatibility. See the project's existing validation evidence and gaps.

### Individual build steps

From the root of this repository, for each game (`anno1404`, `anno1404-venice`):

```sh
python3.13 -m venv .venv
.venv/bin/python -m pip install -r requirements-dev.txt
.venv/bin/python tools/setup.py --game-dir "$PWD/games/anno1404" \
    --install "/path/to/Anno 1404 Gold Edition"
.venv/bin/python tools/build.py --game-dir "$PWD/games/anno1404" --regenerate
```

`setup.py` links your installation at `<game>/original` and writes listings to
`<game>/analysis` from the profile's function tables, about 15 seconds for
each game. With `--ghidra --ghidra-home ...` Ghidra exports them instead, 15 to
30 minutes for each game. `build.py` translates and
compiles into `<game>/build`, about 30 minutes and 5 GB. All three are ignored by
git. The game's files are read from your installation at run time.

## Run

Double-click `Launch Anno 1404.command` or `Launch Anno 1404 Venice.command` in
the game's directory. Profiles and saves stay in `<game>/build/profiles`.

## Package

From the kit root, package a game prepared by the individual steps above:

```sh
.venv/bin/python tools/recomp/package.py --game-dir "$PWD/games/anno1404" --preset macos --version v0.1.0
```

The zip lands in `dist/`, with the app, `LICENSE`, `NOTICE` and the player's
`tools/release/README.txt`. It has no game data, but the app contains code
translated from the game's executable, so do not publish it. It has an ad hoc
signature and is not notarized.

## Venice

`Addon.exe` is the base game's code rebuilt with the expansion, so its addresses
differ. `tools/match_functions.py` and `tools/map_bytes.py` carried the base
game's entry points across, and `tools/stub_exports.py` wrote the
`[imports.stubs]` table. Multiplayer does not work: `NetComEngine3.dll` needs a
C++ runtime the game does not ship, so stubs stand in for it.
