#!/bin/bash
# Private copy of the game data for harness runs (saves and settings go there).
set -e
SRC="${1:-$(cd "$(dirname "$0")/../.." && pwd)/Program Files/Eidos/Total Overdose}"
DST="$HOME/.cache/tod-game"; mkdir -p "$DST" "$HOME/.cache/tod-state"
cp -ru "$SRC/." "$DST/"
du -sh "$DST"; ls "$DST"
