#!/usr/bin/env python3
"""Build native Anno 1404/Venice Mac apps from the owner's GOG 2.01 v3 copy.

Keep private originals, listings and builds in --work-dir, outside the source
checkout. This orchestrates the existing static recompiler; it does not bundle
Wine or bypass the supported executable hashes.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shlex
import shutil
import subprocess
import sys

KIT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(KIT / "tools"))
import game_config  # noqa: E402
import setup as game_setup  # noqa: E402

GAMES = {"base": "anno1404", "venice": "anno1404-venice"}
PRIVATE_DIRS = {"original", "analysis", "build", "dist", ".git", ".venv", "__pycache__"}


def selected_games(choice):
    """Return stable game IDs; each has its own executable and translation."""
    return list(GAMES.values()) if choice == "both" else [GAMES[choice]]


def checked_work_dir(path, install=None):
    """Keep generated files outside the kit and away from the supplied installation."""
    work = path.expanduser().resolve()
    if work == KIT or KIT in work.parents or work in KIT.parents:
        raise ValueError("--work-dir must be outside the source checkout and not one of its parents")
    if install:
        original = install.expanduser().resolve()
        if work == original or original in work.parents or work in original.parents:
            raise ValueError("--work-dir and --install must be separate directory trees")
    return work


def copy_profile(source, destination):
    """Copy authored inputs only, refusing to overwrite any customized work copy."""
    resolved = destination.resolve()
    if destination.is_symlink() or resolved == KIT or KIT in resolved.parents:
        raise ValueError("Work profiles must not resolve inside the source checkout")
    link = destination / "kit"
    if (link.exists() or link.is_symlink()) and link.resolve() != KIT:
        raise ValueError(f"Preserving existing kit path: {link}")
    files = []
    for here, dirs, names in os.walk(source, followlinks=False):
        dirs[:] = [d for d in dirs if d not in PRIVATE_DIRS and not (Path(here) / d).is_symlink()]
        for name in names:
            p = Path(here) / name
            if p.is_symlink() or name in [".DS_Store", "convert_gog.py", "test_convert_gog.py"]:
                continue
            q = destination / p.relative_to(source)
            if q.is_symlink() or (q.exists() and (not q.is_file() or q.read_bytes() != p.read_bytes())):
                raise ValueError(f"Preserving customized profile file: {q}; use a new --work-dir")
            files.append((p, q))
    for p, q in files:
        q.parent.mkdir(parents=True, exist_ok=True)
        if not q.exists():
            shutil.copy2(p, q)
    # The developer launchers use the standard <game>/kit layout.
    if not link.exists() and not link.is_symlink():
        link.symlink_to(KIT, target_is_directory=True)


def validate_install(directory, game_ids):
    """Apply the existing executable checks plus every auxiliary module hash."""
    for game_id in game_ids:
        cfg = game_config.load(KIT / "games" / game_id)
        game_setup.validate_game(directory, cfg["game"]["executable"], cfg["game"]["sha256"],
                                 cfg.get("setup", {}).get("required_dirs", ()))
        for module in cfg["aux_modules"]:
            # Use the declared path, not its resolved original/ symlink. A
            # developer may already have prepared this profile for another copy.
            relative = Path(cfg["modules"]["aux"][module["key"]]["path"])
            if relative.is_absolute() or ".." in relative.parts or relative.parts[0] != "original":
                raise ValueError("Auxiliary game modules must live below original/")
            image = directory.joinpath(*relative.parts[1:])
            if not image.is_file() or hashlib.sha256(image.read_bytes()).hexdigest() != module["sha256"]:
                raise ValueError(f"Unsupported or missing auxiliary module: {image}")
    return directory.resolve()


def find_install(directory, game_ids):
    """Find exactly one supported installation in an extracted Inno payload."""
    executable = game_config.load(KIT / "games" / game_ids[0])["game"]["executable"]
    candidates = [directory] if (directory / executable).is_file() else []
    candidates += [p.parent for p in directory.rglob(executable) if p.parent not in candidates]
    valid = []
    for candidate in candidates:
        try:
            valid.append(validate_install(candidate, game_ids))
        except ValueError:
            pass
    if len(valid) != 1:
        raise ValueError("Expected exactly one supported GOG 2.01 v3 installation; "
                         "other GOG versions and History Edition require different profiles")
    return valid[0]


def run(command):
    """Run documented kit tools with argument boundaries and errors preserved."""
    print(shlex.join([str(x) for x in command]), flush=True)
    subprocess.run([str(x) for x in command], cwd=KIT, check=True)


def commands_for(game_id, work, install, args):
    """Use the same setup/build/package entry points as a manual clean build."""
    game = work / "games" / game_id
    setup = [sys.executable, KIT / "tools/setup.py", "--game-dir", game, "--install", install]
    if args.ghidra_home:
        setup += ["--ghidra-home", args.ghidra_home]
    if args.java_home:
        setup += ["--java-home", args.java_home]
    return [setup,
            [sys.executable, KIT / "tools/build.py", "--game-dir", game, "--regenerate", "--jobs", str(args.jobs)],
            [sys.executable, KIT / "tools/recomp/package.py", "--game-dir", game,
             "--preset", "macos", "--version", args.version, "--out", args.out or work / "releases"]]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--install", type=Path, help="Supported extracted/installed GOG game directory")
    source.add_argument("--installer", type=Path, help="GOG offline setup .exe; keep its .bin parts beside it")
    parser.add_argument("--work-dir", type=Path, required=True, help="Private originals, analysis and build outputs")
    parser.add_argument("--game", choices=["base", "venice", "both"], default="both")
    parser.add_argument("--ghidra-home", type=Path, default=os.environ.get("GHIDRA_HOME"))
    parser.add_argument("--java-home", type=Path, default=os.environ.get("JAVA_HOME"))
    parser.add_argument("--out", type=Path, help="Release archives; default <work-dir>/releases")
    parser.add_argument("--version", default="v0.1.0-local")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--plan", action="store_true", help="Print the workflow without creating files or running tools")
    args = parser.parse_args(argv)
    try:
        if args.jobs < 1:
            raise ValueError("--jobs must be positive")
        if not args.version or any(x in args.version for x in ["/", "\\", "\0"]):
            raise ValueError("--version must be a filename-safe release label")
        work = checked_work_dir(args.work_dir, args.install)
        if args.out:
            args.out = checked_work_dir(args.out, args.install)
        output = args.out or work / "releases"
        if (output / "stage-macos").exists() or (output / "stage-macos").is_symlink():
            raise ValueError("Preserving existing stage-macos directory; inspect it or use another --out")
        ids = selected_games(args.game)
        supplied = (args.install or args.installer).expanduser().resolve()
        if not supplied.exists():
            raise ValueError(f"Game input does not exist: {supplied}")
        if args.installer and (not supplied.is_file() or supplied.suffix.lower() != ".exe"):
            raise ValueError("--installer requires the GOG setup .exe, with its .bin parts alongside it")
        install = supplied if args.install else work / "installation"
        if args.plan:
            if args.installer:
                print(shlex.join(["innoextract", "--extract", "--output-dir", str(work / "installation"), str(supplied)]))
                print("Detect the extracted game root and validate executable/auxiliary-module SHA-256 values.")
            else:
                validate_install(install, ids)
            for game_id in ids:
                print(f"Copy source profile {game_id} into {work / 'games' / game_id}; preserve existing files.")
                for command in commands_for(game_id, work, install, args):
                    print(shlex.join([str(x) for x in command]))
            return 0
        if platform.system() != "Darwin" or platform.machine() not in ["arm64", "aarch64"]:
            raise ValueError("This conversion workflow targets an Apple Silicon Mac")
        # Profiles with a function table for every image need no Ghidra;
        # otherwise each pins the Ghidra release its listings come from.
        need_ghidra = [i for i in ids if not game_setup.tables_cover(KIT / "games" / i,
                                                                     game_config.load(KIT / "games" / i))]
        if need_ghidra:
            versions = {game_config.load(KIT / "games" / i).get("setup", {}).get(
                "ghidra_version", game_setup.GHIDRA_VERSION) for i in need_ghidra}
            if len(versions) != 1:
                raise ValueError(f"The selected games pin different Ghidra releases: {sorted(versions)}")
            version = versions.pop()
            if not args.ghidra_home:
                raise ValueError(f"Set --ghidra-home or GHIDRA_HOME to Ghidra {version}")
            ghidra = args.ghidra_home.expanduser().resolve()
            properties = ghidra / "Ghidra/application.properties"
            if not properties.is_file() or f"application.version={version}\n" not in properties.read_text():
                raise ValueError(f"Use Ghidra {version}, as the game profiles pin")
            args.ghidra_home = ghidra
        if args.installer:
            extracted = work / "installation"
            if extracted.exists() and any(extracted.iterdir()):
                install = find_install(extracted, ids)
            else:
                extractor = shutil.which("innoextract")
                if not extractor:
                    raise ValueError("Raw GOG installers need innoextract: brew install innoextract")
                extracted.mkdir(parents=True, exist_ok=True)
                run([extractor, "--extract", "--output-dir", extracted, supplied])
                install = find_install(extracted, ids)
        else:
            install = validate_install(install, ids)
        for game_id in ids:
            game = work / "games" / game_id
            copy_profile(KIT / "games" / game_id, game)
            for command in commands_for(game_id, work, install, args):
                run(command)
        receipt = {"kit_revision": subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=KIT, text=True).strip(),
                   "kit_has_local_changes": bool(subprocess.check_output(
                       ["git", "status", "--porcelain", "--untracked-files=normal"], cwd=KIT, text=True).strip()),
                   "games": ids, "original_installation": str(install),
                   "release_directory": str(args.out or work / "releases")}
        (work / "conversion.json").write_text(json.dumps(receipt, indent=2) + "\n")
        print("Conversion complete. Keep the extracted installation: the apps read its game assets.")
        print("Player saves/profiles are separate from the compiler's generated files.")
        return 0
    except (ValueError, OSError, KeyError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Conversion failed: {error}\n")


if __name__ == "__main__":
    raise SystemExit(main())
