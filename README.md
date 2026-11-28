# Anno 1404 for Apple silicon Macs

A static recompilation of **Anno 1404** and its expansion **Venice** into native
macOS apps. A translator turns the game's 32-bit x86 code into C, which is
compiled for arm64. A runtime and host layer (Win32, Direct3D 9 on Metal, Miles
sound, Bink video) runs it. No emulator, Wine or Windows is involved at run time.

This repository holds **no game files**: no executables, data, artwork, audio,
translated code or disassembly. You need your own copy of the game, and the
conversion runs on your Mac. This project is not affiliated with or endorsed
by Ubisoft, Blue Byte or Related Designs.

## The version you need

Only one release is supported: the **GOG.com "Anno 1404: Gold Edition"**,
offline installer **2.01 v3 (82734)**. It contains both the base game and
Venice. The converter checks every file below and refuses anything else.

| File in the GOG installer | SHA-256 |
|---|---|
| `setup_anno_1404_2.01_gog_v3_(82734).exe` (866,968 bytes) | `57a6045f00e363213112361e2679addf932a6d654b7f47e32c292072c3f154af` |
| `setup_anno_1404_2.01_gog_v3_(82734)-1.bin` (3,427,073,927 bytes) | `696551aa314f5ef93e378adf765a75585765db583c9cb6306df5ae848da797b1` |

| Installed file | SHA-256 | Used for |
|---|---|---|
| `Anno4.exe` | `b506ab6eff25b4bf47238428da08bb2ee8f24909963029f69248bef65d10e4f0` | Anno 1404 |
| `Addon.exe` | `6ecfb86af68bca02808c48c0062c99a8a06eb768a05523b5f19db12fb540e198` | Venice |
| `bin/granny2.dll` | `a1f1fefb47240f29d71d7ebfa3d756681ac1fa111ddbcf1fb9db96398f89a799` | both |

The installed-file hashes are what is actually required. If you already have
an extracted or installed copy whose three files match, `--install` accepts it.

**Not supported:** Anno 1404 History Edition (Ubisoft Connect, Steam), retail
discs, and other GOG builds. Their executables differ, and every address in
the game profiles belongs to the files above.

### Getting it

1. Buy *Anno 1404: Gold Edition* on [GOG.com](https://www.gog.com).
2. In your GOG library, open the game and choose the **offline backup game
   installers**. Download the `.exe` and the `-1.bin` file into one folder.
   GOG Galaxy is not needed.
3. Check the hashes: `shasum -a 256 setup_anno_1404_2.01_gog_v3_*`.

If GOG offers a newer installer version than 2.01 v3, it is not supported until
its files have their own profile.

## Requirements

- A Mac with Apple silicon and the Xcode command-line tools (`xcode-select --install`).
- [Homebrew](https://brew.sh), then `brew install python@3.13 innoextract`. CMake and
  Ninja come from `requirements-dev.txt`.
- About 20 GB of free disk space: the extracted game (3.5 GB) and two builds.

Ghidra and Java are **not** needed. Each game profile carries a function table
(`games/<id>/functions/*.tsv`). These hold only addresses: where each function
starts and which address ranges hold its instructions. `tools/recomp/listings.py`
reads your own executable at those addresses and writes the listings the
translator reads. For these files the result is byte-identical to Ghidra's.

## Build both games

```sh
git clone <this repository> anno1404-recomp
cd anno1404-recomp
python3.13 -m venv .venv
.venv/bin/python -m pip install -r requirements-dev.txt
.venv/bin/python games/anno1404/tools/convert_gog.py \
    --installer "$HOME/Downloads/setup_anno_1404_2.01_gog_v3_(82734).exe" \
    --work-dir "$HOME/Anno1404" \
    --game both
```

The converter:

1. extracts the installer with innoextract into `<work-dir>/installation` and
   checks the hashes above;
2. copies each game profile to `<work-dir>/games/<id>` and writes its listings
   from the function tables (seconds);
3. translates and compiles each game (the long step);
4. packages `Anno1404Recomp.app` and the Venice app as zips in `<work-dir>/releases`.

Use `--game base` or `--game venice` for one game, `--install <folder>` for an
already extracted copy, and `--plan` to print the steps without doing them. All
generated files stay in the work directory; the clone is never written to.

## Play

Unzip the apps from `<work-dir>/releases` and open them. Both read the game data
from `<work-dir>/installation`, so keep that folder. A moved app asks for it on
first launch. The apps are signed ad hoc, not notarized: the first time,
right-click and choose Open. Saves and settings live in the app's profile folder.

**Do not share the built apps or zips.** They contain code translated from the
game's executable. Share this repository instead.

## Known limits

- Venice multiplayer does not work: `NetComEngine3.dll` needs a C++ runtime the
  game does not ship, so stubs stand in for it.
- Only the GOG 2.01 v3 files above have profiles.

## Repository layout

| Path | What it holds |
|---|---|
| `games/anno1404/`, `games/anno1404-venice/` | game profiles: `game.toml` (hashes, addresses, settings), `globals.toml`, function tables, the converter, release notes |
| `tools/` | setup, build and packaging scripts; `tools/recomp/` holds the translator and `listings.py` |
| `runtime/`, `dx/`, `host/`, `platform/` | x86 runtime, Win32 and DirectX shims, Metal/SDL host, OS layer |
| `third_party/` | vendored libraries, each with its licence |
| `docs/` | architecture, code guide, testing, and the [recomp-kit overview](docs/recomp-kit.md) |

The per-game details, individual build steps and packaging options are in
[games/anno1404/README.md](games/anno1404/README.md). Contributor notes are in
[CONTRIBUTING.md](CONTRIBUTING.md) and [docs/testing.md](docs/testing.md).

## Credits and licence

Built on [recomp-kit](https://github.com/veritr1x/recomp-kit) by veritr1x. The
native code and tools are under the MIT licence in [LICENSE](LICENSE). Vendored
libraries keep their own licences; see [NOTICE](NOTICE). Anno 1404 and all its
code and data remain the property of their owners.
