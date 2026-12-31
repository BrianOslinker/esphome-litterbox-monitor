#!/bin/sh
# Plays the scenarios of test_sim.py through components/litterbox. Needs ARDUINOJSON, its src folder.
set -e
: "${ARDUINOJSON:?set it to the src folder of ArduinoJson}"
here=$(cd "$(dirname "$0")" && pwd)
src=$here/../../components/litterbox
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
# Every ESPHome and ESP-IDF header it includes is the one stub.
grep -hoE '#include ["<](esphome|esp_|freertos)[^">]*' "$src"/*.h "$src"/*.cpp | sed 's/#include .//' | sort -u |
  while read -r h; do
    mkdir -p "$tmp/$(dirname "$h")"
    echo '#include "esphome_stub.h"' > "$tmp/$h"
  done
pids=
for file in "$here"/box_sim.cpp "$src"/*.cpp; do
  ${CXX:-c++} -std=c++20 -O1 -Wall -fno-access-control -DSA_RING_SAMPLES=4096 -I "$tmp" -I "$here/../totals_test" -I "$src" \
    -isystem "$ARDUINOJSON" -c "$file" -o "$tmp/$(basename "$file").o" &
  pids="$pids $!"
done
for pid in $pids; do wait "$pid"; done
${CXX:-c++} -o "$tmp/box_sim" "$tmp"/*.o
BOX_SIM="$tmp/box_sim" python3 "$here/test_sim.py" "$@"
