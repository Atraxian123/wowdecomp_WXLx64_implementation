#!/bin/sh
set -e
cd "$(dirname "$0")/../.."
g++ -std=c++17 -Wall -Wextra -I. Tools/WxlModuleTest/spellfx_hub_test.cpp -o /tmp/spellfx_hub_test
/tmp/spellfx_hub_test
