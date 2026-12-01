#!/bin/sh
# Builds the spell visual extra module and its test off Windows and runs them in a scratch folder.
#   sh Tools/WxlModuleTest/run_spell_visual_extra_tests.sh
set -e
R=$(cd "$(dirname "$0")/../.." && pwd)
M=$R/Engine/Source/WXLModules/SpellVisualExtra
T=$R/Tools/WxlModuleTest
W=$(mktemp -d)
cd "$W"
g++ -std=c++17 -O1 -fPIC -shared -fvisibility=hidden -Wall -Wextra -I "$R/Engine/Source/WXL/Sdk" -I "$M" "$M"/*.cpp -o libwxl_spellvisualextra.so
g++ -std=c++17 -O1 -Wall -Wextra -I "$R/Engine/Source/WXL/Sdk" -I "$M" "$T/spell_visual_extra_test.cpp" -ldl -o spell_visual_extra_test
./spell_visual_extra_test ./libwxl_spellvisualextra.so
g++ -std=c++17 -O1 -Wall -Wextra -I "$R" "$T/spell_visual_projectile_test.cpp" -o spell_visual_projectile_test
./spell_visual_projectile_test
