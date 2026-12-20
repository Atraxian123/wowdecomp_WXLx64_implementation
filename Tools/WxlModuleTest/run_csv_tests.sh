#!/bin/sh
# Builds the shared CSV header's test with g++ and runs it. Extra arguments are CSV files whose parse is printed.
#   ./run_csv_tests.sh [file.csv ...]        (exit code 0 = everything passed)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$HERE/../.." && pwd)
OUT=${TMPDIR:-/tmp}/wxl_csv_test
mkdir -p "$OUT"
g++ -std=c++17 -O2 -Wall -Wextra -I "$R/Engine/Source/WXL/Sdk" "$HERE/csv_test.cpp" -o "$OUT/csv_test"
"$OUT/csv_test" "$@"
# the visual-effects parsers on the shared reader (header, separators, BOM, comments, line numbers in the messages)
g++ -std=c++17 -O2 -Wall -Wextra -I "$R/Engine/Source/WXL/Sdk" -I "$R/Engine/Source/WXLModules/SpellVisualExtra" "$HERE/csv_readers_test.cpp" -o "$OUT/csv_readers_test"
"$OUT/csv_readers_test"
