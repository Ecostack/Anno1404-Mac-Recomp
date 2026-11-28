#!/bin/sh
# Start the native build with its own profile.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
exec "$root/../../.venv/bin/python" "$root/../anno1404/tools/run_native.py" --game-dir "$root"
