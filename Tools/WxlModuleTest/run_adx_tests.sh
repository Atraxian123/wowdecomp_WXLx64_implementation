#!/bin/sh
# Builds and runs the .adx reader test from the repository root: run_adx_tests.sh <folder with the .adx/.adt/.mpx files>
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${TMPDIR:-/tmp}/adx_reader_test"
mkdir -p "$OUT"
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -Wall -Wextra -I "$ROOT" \
    "$ROOT/Tools/WxlModuleTest/adx_reader_test.cpp" "$ROOT/WoW/Source/WorldClient/AdxFile.cpp" -o "$OUT/adx_reader_test"
"$OUT/adx_reader_test" "${1:?usage: run_adx_tests.sh <folder>}"
