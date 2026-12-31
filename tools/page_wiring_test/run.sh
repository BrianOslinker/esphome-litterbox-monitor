#!/bin/sh
# Runs box_page and setup_page against components/litterbox on this computer. VERBOSE=1 shows its log.
set -e
here=$(cd "$(dirname "$0")" && pwd)
components="$here"/../../components
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
# The components' own headers are the real ones; every other ESPHome and ESP-IDF header is the stub.
mkdir -p "$tmp/esphome/components"
for c in litterbox scale_source box_page setup_page; do ln -s "$(cd "$components/$c" && pwd)" "$tmp/esphome/components/$c"; done
grep -hoE '#include ["<](esphome|esp_|freertos)[^">]*' "$components"/litterbox/*.h "$components"/litterbox/*.cpp \
  "$components"/box_page/*.h "$components"/box_page/*.cpp "$components"/setup_page/*.h "$components"/setup_page/*.cpp |
  sed 's/#include .//' | sort -u | while read -r h; do
  [ -e "$tmp/$h" ] && continue
  mkdir -p "$tmp/$(dirname "$h")"
  echo '#include "web_stub.h"' > "$tmp/$h"
done
${CXX:-c++} -std=c++20 -O1 -Wall -DSA_RING_SAMPLES=4096 -include web_stub.h -I "$tmp" -I "$here" \
  -I "$here"/../totals_test -o "$tmp/test" "$here"/wiring_test.cpp "$components"/litterbox/*.cpp \
  "$components"/box_page/box_page.cpp "$components"/setup_page/setup_page.cpp
"$tmp/test"
