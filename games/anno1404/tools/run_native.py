#!/usr/bin/env python3
"""Run a built Anno 1404 game for a bounded time with an isolated profile.

    games/anno1404/tools/run_native.py [--game-dir games/anno1404-venice] [--timeout 300]

Frames land in <game>/build/native-metal-frames, the log in <game>/logs. Without
--timeout it runs like the launcher: until the game quits.
"""
from datetime import datetime, timezone
from pathlib import Path
import argparse
import json
import os
import shutil
import subprocess
import sys
import time
import tomllib

ENGINE_INI = Path(__file__).resolve().parents[1] / 'profile/Engine.ini'


def seed_profile(profile):
    """Direct3D 9 and the settings these builds were tested with."""
    for folder in ('.', 'AppData/Ubisoft/Anno1404/Config', 'AppData/Ubisoft/Anno1404Addon/Config'):
        config = profile / folder / 'Engine.ini'
        config.parent.mkdir(parents=True, exist_ok=True)
        if not config.exists():
            shutil.copy2(ENGINE_INI, config)
    for folder in ('Documents', 'Temp'):
        (profile / folder).mkdir(exist_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--game-dir', type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument('--timeout', type=int, default=0)
    parser.add_argument('--capture-every', type=int, default=0)
    args = parser.parse_args()
    root = args.game_dir.resolve()
    game = tomllib.loads((root / 'game.toml').read_text())['game']
    app = game['app_name']
    binary = root / f'build/{app}.app/Contents/MacOS/{app}'
    if not binary.is_file():
        sys.exit('Build the game first; see games/anno1404/README.md')
    profile = Path(os.environ.get('RECOMP_PROFILE_DIR', root / 'build/profiles/default'))
    seed_profile(profile)
    logs = root / 'logs'
    logs.mkdir(exist_ok=True)
    stamp = datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
    frames = root / 'build/native-metal-frames' / stamp
    exe = str(root / game['developer_exe'])
    env = dict(os.environ, RECOMP_EXE=exe, RECOMP_PROFILE_DIR=str(profile),
               RECOMP_LOG=os.environ.get('RECOMP_LOG', '1'),
               RECOMP_BACKGROUND_RUN=os.environ.get('RECOMP_BACKGROUND_RUN', '1'),
               RECOMP_D3D9_SCALE=os.environ.get('RECOMP_D3D9_SCALE', '1'),
               RECOMP_DISCOVERY=str(root / 'build/recomp/discovered-app.txt'))
    if args.capture_every:
        env.update(RECOMP_HOST_DUMP_EVERY=str(args.capture_every), RECOMP_HOST_DUMP_DIR=str(frames))
    with (logs / 'native-app.log').open('w') as out:
        process = subprocess.Popen([str(binary), '--exe', exe], cwd=root, env=env,
                                   stdout=out, stderr=subprocess.STDOUT)
        (logs / 'native-app.pid').write_text(str(process.pid) + '\n')
        try:
            result = process.wait(timeout=args.timeout or None)
        except subprocess.TimeoutExpired:
            process.terminate()
            try:
                result = process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                result = process.wait()
    print(json.dumps({'returncode': result, 'frames': str(frames), 'profile': str(profile)}, indent=2))
    return 0 if args.timeout else result


if __name__ == '__main__':
    sys.exit(main())
