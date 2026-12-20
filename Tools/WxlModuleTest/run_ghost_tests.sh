#!/bin/sh
# Builds and runs the ghost effect table and effect library tests (no engine, no Windows needed).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$HERE/../.." && pwd)
OUT=${TMPDIR:-/tmp}/wxl_ghost_test
mkdir -p "$OUT"
g++ -std=c++20 -O1 -g -w -fsanitize=address,undefined -I "$R" "$HERE/ghost_table_test.cpp" -o "$OUT/ghost_table_test"
"$OUT/ghost_table_test"
g++ -std=c++20 -O1 -g -w -fsanitize=address,undefined -I "$R" -I "$R/Engine/Source/WXL/Sdk" "$HERE/visual_effects_csv_test.cpp" -o "$OUT/visual_effects_csv_test"
"$OUT/visual_effects_csv_test"
